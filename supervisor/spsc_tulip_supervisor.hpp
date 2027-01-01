#pragma once

#include "../include/config.hpp"
#include "../include/payload.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace octulip::supervisor {

// ============================================================================
// SpscTulipSupervisor — RMW-Free (0-CAS) Single-Owner-per-Stage Supervisor
//
// Design contract (strictly enforced by caller ownership):
//   - At most ONE Feed thread, ONE Grain thread, and ONE Harvest thread may
//     operate on any given pool_id concurrently.
//   - Zero RMW instructions (no CAS / fetch_add / exchange): every state
//     transition uses std::atomic<uint32_t> load(acquire/relaxed) and
//     store(release/relaxed), compiling to plain mov on x86-64 and
//     ldar/stlr on ARM64 with zero C++ Data Race UB.
//   - Each PetalSlot occupies a dedicated 64B cache line (24 isolated lines
//     across 8 pools) and each stage cursor occupies its own 64B cache line.
//   - For MPMC pools or cross-pool Q3 neighbor swaps, use
//     OctahedralMemorySupervisor instead.
// ============================================================================
class SpscTulipSupervisor {
private:
    static constexpr size_t kCacheLine = 64;

    struct alignas(kCacheLine) PetalSlot {
        std::atomic<uint32_t> state{0};
        octulip::core::BankPayload* bank{nullptr};
    };
    static_assert(sizeof(PetalSlot) == kCacheLine && alignof(PetalSlot) == kCacheLine,
                  "Each PetalSlot must occupy a dedicated 64B cache line");

    struct alignas(kCacheLine) Tulip {
        std::array<PetalSlot, 3> slots{};
        alignas(kCacheLine) uint8_t feed_cursor{0};
        alignas(kCacheLine) uint8_t grain_cursor{0};
        alignas(kCacheLine) uint8_t harvest_cursor{0};
    };

    static bool checked_mul_size(size_t a, size_t b, size_t& out) noexcept {
        if (a != 0 && b > (~size_t{0}) / a) return false;
        out = a * b;
        return true;
    }

    static constexpr uint8_t next_slot(uint8_t idx) noexcept {
        return static_cast<uint8_t>(idx == 2 ? 0 : idx + 1);
    }

    std::array<Tulip, octulip::core::POOL_COUNT> tulips_{};
    std::unique_ptr<octulip::core::BankPayload[]> heap_backing_{};
    bool arena_backed_{false};

public:
    SpscTulipSupervisor() = default;
    SpscTulipSupervisor(const SpscTulipSupervisor&)            = delete;
    SpscTulipSupervisor& operator=(const SpscTulipSupervisor&) = delete;
    SpscTulipSupervisor(SpscTulipSupervisor&&)                 = delete;
    SpscTulipSupervisor& operator=(SpscTulipSupervisor&&)      = delete;

    [[nodiscard]] bool initialize() noexcept {
        arena_backed_ = false;
        constexpr size_t total_petals = octulip::core::POOL_COUNT * 3;
        try {
            heap_backing_ = std::make_unique<octulip::core::BankPayload[]>(total_petals);
        } catch (...) {
            reset();
            return false;
        }

        size_t cursor = 0;
        for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
            Tulip& tulip = tulips_[i];
            tulip.feed_cursor = 0;
            tulip.grain_cursor = 0;
            tulip.harvest_cursor = 0;
            for (size_t j = 0; j < 3; ++j) {
                auto* ptr = &heap_backing_[cursor++];
                ptr->clear();
                tulip.slots[j].bank = ptr;
                tulip.slots[j].state.store(0, std::memory_order_release);
            }
        }
        return true;
    }

    [[nodiscard]] bool initialize_in_arena(std::byte* arena_base, size_t arena_bytes) noexcept {
        arena_backed_ = false;
        if (!arena_base) return false;
        if ((reinterpret_cast<std::uintptr_t>(arena_base) %
             alignof(octulip::core::BankPayload)) != 0) {
            return false;
        }

        constexpr size_t total_petals = octulip::core::POOL_COUNT * 3;
        size_t required = 0;
        if (!checked_mul_size(total_petals, sizeof(octulip::core::BankPayload), required) ||
            arena_bytes < required) {
            return false;
        }

        heap_backing_.reset();
        auto* base = reinterpret_cast<octulip::core::BankPayload*>(arena_base);
        size_t cursor = 0;
        for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
            Tulip& tulip = tulips_[i];
            tulip.feed_cursor = 0;
            tulip.grain_cursor = 0;
            tulip.harvest_cursor = 0;
            for (size_t j = 0; j < 3; ++j) {
                auto* ptr = &base[cursor++];
                ptr->clear();
                tulip.slots[j].bank = ptr;
                tulip.slots[j].state.store(0, std::memory_order_release);
            }
        }
        arena_backed_ = true;
        return true;
    }

    [[nodiscard]] bool is_arena_backed() const noexcept { return arena_backed_; }

    void reset() noexcept {
        arena_backed_ = false;
        heap_backing_.reset();
        for (auto& tulip : tulips_) {
            tulip.feed_cursor = 0;
            tulip.grain_cursor = 0;
            tulip.harvest_cursor = 0;
            for (auto& slot : tulip.slots) {
                slot.bank = nullptr;
                slot.state.store(0, std::memory_order_release);
            }
        }
    }

    // --- Feed Stage (single owner per pool_id, 0 CAS) ---
    [[nodiscard]] octulip::core::BankPayload* grant_feed_slot(uint8_t pool_id) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return nullptr;
        Tulip& tulip = tulips_[pool_id];
        PetalSlot& slot = tulip.slots[tulip.feed_cursor];
        if (!slot.bank) [[unlikely]] return nullptr;
        if (slot.state.load(std::memory_order_acquire) != 0u) [[unlikely]] return nullptr;
        slot.state.store(1u, std::memory_order_relaxed);
        slot.bank->header.status = octulip::core::BankState::Writing;
        return slot.bank;
    }

    bool commit_feed(uint8_t pool_id, uint32_t bytes) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return false;
        Tulip& tulip = tulips_[pool_id];
        const uint8_t idx = tulip.feed_cursor;
        PetalSlot& slot = tulip.slots[idx];
        if (!slot.bank || slot.state.load(std::memory_order_relaxed) != 1u) [[unlikely]] return false;
        slot.bank->header.payload_bytes = bytes;
        slot.bank->header.status = octulip::core::BankState::Ready;
        tulip.feed_cursor = next_slot(idx);
        slot.state.store(2u, std::memory_order_release);
        return true;
    }

    bool commit_feed(uint8_t pool_id, const octulip::core::BankPayload* bank, uint32_t bytes) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
        const Tulip& tulip = tulips_[pool_id];
        if (tulip.slots[tulip.feed_cursor].bank != bank) return false;
        return commit_feed(pool_id, bytes);
    }

    // --- Grain Stage (single owner per pool_id, 0 CAS) ---
    [[nodiscard]] octulip::core::BankPayload* grant_grain_slot(uint8_t pool_id) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return nullptr;
        Tulip& tulip = tulips_[pool_id];
        PetalSlot& slot = tulip.slots[tulip.grain_cursor];
        if (!slot.bank) [[unlikely]] return nullptr;
        if (slot.state.load(std::memory_order_acquire) != 2u) [[unlikely]] return nullptr;
        slot.state.store(3u, std::memory_order_relaxed);
        slot.bank->header.status = octulip::core::BankState::Reading;
        return slot.bank;
    }

    bool commit_grain(uint8_t pool_id) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return false;
        Tulip& tulip = tulips_[pool_id];
        const uint8_t idx = tulip.grain_cursor;
        PetalSlot& slot = tulip.slots[idx];
        if (!slot.bank || slot.state.load(std::memory_order_relaxed) != 3u) [[unlikely]] return false;
        slot.bank->header.status = octulip::core::BankState::Harvested;
        tulip.grain_cursor = next_slot(idx);
        slot.state.store(4u, std::memory_order_release);
        return true;
    }

    bool commit_grain(uint8_t pool_id, const octulip::core::BankPayload* bank) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
        const Tulip& tulip = tulips_[pool_id];
        if (tulip.slots[tulip.grain_cursor].bank != bank) return false;
        return commit_grain(pool_id);
    }

    // --- Harvest Stage (single owner per pool_id, 0 CAS) ---
    [[nodiscard]] octulip::core::BankPayload* grant_harvest_slot(uint8_t pool_id) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return nullptr;
        Tulip& tulip = tulips_[pool_id];
        PetalSlot& slot = tulip.slots[tulip.harvest_cursor];
        if (!slot.bank) [[unlikely]] return nullptr;
        if (slot.state.load(std::memory_order_acquire) != 4u) [[unlikely]] return nullptr;
        slot.state.store(5u, std::memory_order_relaxed);
        return slot.bank;
    }

    bool release_harvest_slot(uint8_t pool_id) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return false;
        Tulip& tulip = tulips_[pool_id];
        const uint8_t idx = tulip.harvest_cursor;
        PetalSlot& slot = tulip.slots[idx];
        if (!slot.bank || slot.state.load(std::memory_order_relaxed) != 5u) [[unlikely]] return false;
        slot.bank->clear();
        tulip.harvest_cursor = next_slot(idx);
        slot.state.store(0u, std::memory_order_release);
        return true;
    }

    bool release_harvest_slot(uint8_t pool_id, const octulip::core::BankPayload* bank) noexcept {
        if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
        const Tulip& tulip = tulips_[pool_id];
        if (tulip.slots[tulip.harvest_cursor].bank != bank) return false;
        return release_harvest_slot(pool_id);
    }
};

} // namespace octulip::supervisor
