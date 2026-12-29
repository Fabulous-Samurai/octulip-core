#pragma once

// ============================================================================
// include/ipc/shm_spsc_channel.hpp — Cross-Process 1P-1C Wait-Free SPSC Ring
//
// Offset/index-only flat POD layout mapped inside ShmArena.
// Zero raw pointers inside shared memory — 100% ASLR-safe across processes.
// Power-of-2 capacity with cache-line-isolated head and tail counters.
// ============================================================================

#include "shm_arena.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string_view>
#include <type_traits>

namespace octulip::ipc {

template <typename T, std::size_t Capacity>
    requires (std::is_trivially_copyable_v<T> &&
              alignof(T) <= alignof(ShmHeader) &&
              Capacity >= 2 &&
              std::has_single_bit(Capacity))
class ShmSpscChannel {
public:
    struct alignas(64) SharedRing {
        alignas(64) std::atomic<uint64_t> head{0};
        alignas(64) std::atomic<uint64_t> tail{0};
        alignas(64) T slots[Capacity];
    };

    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "ShmSpscChannel requires lock-free 64-bit atomics");

    static constexpr std::size_t kMask = Capacity - 1;
    static constexpr uint64_t kLayoutHash =
        fnv1a64_mix(
            fnv1a64_mix(
                fnv1a64_mix(
                    fnv1a64_mix(fnv1a64_str("OCTULIP_SHM_SPSC_V1"), sizeof(T)),
                    alignof(T)),
                Capacity),
            sizeof(SharedRing));

    ShmSpscChannel() noexcept = default;
    ~ShmSpscChannel() noexcept = default;

    ShmSpscChannel(const ShmSpscChannel&) = delete;
    ShmSpscChannel& operator=(const ShmSpscChannel&) = delete;
    ShmSpscChannel(ShmSpscChannel&&) noexcept = default;
    ShmSpscChannel& operator=(ShmSpscChannel&&) noexcept = default;

    [[nodiscard]] bool create(std::string_view name, bool unlink_on_close = true) noexcept {
        if (!arena_.open(name, sizeof(SharedRing), kLayoutHash, ShmMode::OwnerCreate, unlink_on_close)) {
            return false;
        }
        auto* r = new (arena_.payload_data()) SharedRing();
        r->head.store(0, std::memory_order_relaxed);
        r->tail.store(0, std::memory_order_relaxed);
        arena_.mark_ready();
        return true;
    }

    [[nodiscard]] bool attach(std::string_view name) noexcept {
        return arena_.open(name, sizeof(SharedRing), kLayoutHash, ShmMode::AttachReadWrite, false);
    }

    [[nodiscard]] bool try_push(const T& item) noexcept {
        auto* r = reinterpret_cast<SharedRing*>(arena_.payload_data());
        if (!r) return false;
        const uint64_t h = r->head.load(std::memory_order_relaxed);
        const uint64_t t = r->tail.load(std::memory_order_acquire);
        if ((h - t) >= Capacity) {
            return false; // Ring full
        }
        r->slots[static_cast<std::size_t>(h) & kMask] = item;
        r->head.store(h + 1ULL, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool try_pop(T& out) noexcept {
        auto* r = reinterpret_cast<SharedRing*>(arena_.payload_data());
        if (!r) return false;
        const uint64_t t = r->tail.load(std::memory_order_relaxed);
        const uint64_t h = r->head.load(std::memory_order_acquire);
        if (t == h) {
            return false; // Ring empty
        }
        out = r->slots[static_cast<std::size_t>(t) & kMask];
        r->tail.store(t + 1ULL, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t size_approx() const noexcept {
        const auto* r = reinterpret_cast<const SharedRing*>(arena_.payload_data_const());
        if (!r) return 0;
        const uint64_t h = r->head.load(std::memory_order_acquire);
        const uint64_t t = r->tail.load(std::memory_order_acquire);
        return (h >= t) ? static_cast<std::size_t>(h - t) : 0;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

    void close() noexcept { arena_.close(); }
    [[nodiscard]] bool is_open() const noexcept { return arena_.is_open(); }
    [[nodiscard]] ShmArena& arena() noexcept { return arena_; }
    [[nodiscard]] const ShmArena& arena() const noexcept { return arena_; }

private:
    ShmArena arena_{};
};

} // namespace octulip::ipc
