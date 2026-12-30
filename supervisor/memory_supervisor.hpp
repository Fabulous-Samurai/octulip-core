#pragma once

#include "../include/config.hpp"
#include "../include/payload.hpp"
#include "topology_matrix.hpp"
#include <vector>
#include <memory>
#include <stdexcept>
#include <array>
#include <cstdint>
#include <atomic>
#include <algorithm>
#include <utility>

namespace octulip::supervisor {

class OctahedralMemorySupervisor {
    private:
    struct alignas(64) Tulip {
        std::array<std::atomic<octulip::core::BankPayload*>, 3> petals{};
        alignas(64) std::array<std::atomic<uint32_t>, 3> states{{0, 0, 0}};
    };

    static constexpr uint32_t kStateBridgeLeased = 7;

    std::array<Tulip, octulip::core::POOL_COUNT> tulips_{};
    std::unique_ptr<octulip::core::BankPayload[]> heap_petal_backing_;
    std::array<std::atomic<uint32_t>, octulip::core::POOL_COUNT> bridge_lease_count_{};
    std::array<std::array<std::atomic<uint32_t>, 3>, octulip::core::POOL_COUNT> petal_leases_{};

struct SpinGuard {
    std::atomic_flag& flag;
    explicit SpinGuard(std::atomic_flag& f) noexcept : flag(f) {
        while (flag.test_and_set(std::memory_order_acquire)) {
            octulip::core::cpu_relax();
        }
    }
    ~SpinGuard() noexcept {
        flag.clear(std::memory_order_release);
    }
    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;
};

struct SlabPool {
    alignas(64) std::atomic_flag lock = ATOMIC_FLAG_INIT;
    std::vector<std::unique_ptr<octulip::core::BankPayload[]>> slabs;
    std::vector<octulip::core::BankPayload*> free_banks;
    std::atomic<size_t> active_bank_count{0};
    std::atomic<size_t> capacity{0};
};
std::array<SlabPool, octulip::core::POOL_COUNT> slab_pools_{};
bool arena_backed_{false};

bool expand_pool_locked(SlabPool& pool, size_t num_banks_to_add) const noexcept {
    const size_t cap = pool.capacity.load(std::memory_order_relaxed);
    if (cap > octulip::core::MAX_BANK_COUNT ||
        num_banks_to_add > octulip::core::MAX_BANK_COUNT - cap) {
        return false;
    }
    if (num_banks_to_add == 0) return true;

    try {
        pool.free_banks.reserve(pool.free_banks.size() + num_banks_to_add);
        pool.slabs.reserve(pool.slabs.size() + 1);
        auto new_slab = std::make_unique<octulip::core::BankPayload[]>(num_banks_to_add);
        for (size_t i = 0; i < num_banks_to_add; ++i) {
            new_slab[i].clear();
            pool.free_banks.push_back(&new_slab[i]);
        }
        pool.slabs.push_back(std::move(new_slab));
    } catch (...) {
        return false;
    }
    pool.capacity.store(cap + num_banks_to_add, std::memory_order_release);
    return true;
}

static bool checked_mul_size(size_t a, size_t b, size_t& out) noexcept {
    if (a != 0 && b > (~size_t{0}) / a) return false;
    out = a * b;
    return true;
}

static bool checked_add_size(size_t a, size_t b, size_t& out) noexcept {
    if (b > (~size_t{0}) - a) return false;
    out = a + b;
    return true;
}

void reset_slab_pools_state() noexcept {
    for (auto& pool : slab_pools_) {
        SpinGuard guard(pool.lock);
        pool.free_banks.clear();
        pool.slabs.clear();
        pool.active_bank_count.store(0, std::memory_order_release);
        pool.capacity.store(0, std::memory_order_release);
    }
}

public:
OctahedralMemorySupervisor() = default;

// Standart baslatma (geriye uyumlu: OS heap uzerinden tahsis)
[[nodiscard]] bool initialize(size_t initial_banks_per_pool = 3) noexcept {
    arena_backed_ = false;
    reset_slab_pools_state();
    for (auto& leases : bridge_lease_count_) {
        leases.store(0, std::memory_order_release);
    }
    for (auto& pool_leases : petal_leases_) {
        for (auto& petal_lease : pool_leases) {
            petal_lease.store(0, std::memory_order_release);
        }
    }
    if (initial_banks_per_pool > octulip::core::MAX_BANK_COUNT) return false;

    const size_t total_petals = octulip::core::POOL_COUNT * 3;
    try {
        heap_petal_backing_ = std::make_unique<octulip::core::BankPayload[]>(total_petals);
    } catch (...) {
        return false;
    }

    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            auto* ptr = &heap_petal_backing_[i * 3 + j];
            ptr->clear();
            tulips_[i].petals[j].store(ptr, std::memory_order_relaxed);
            tulips_[i].states[j].store(0, std::memory_order_relaxed);
        }
    }
    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        bool ok = false;
        {
            SlabPool& pool = slab_pools_[i];
            SpinGuard guard(pool.lock);
            ok = expand_pool_locked(pool, initial_banks_per_pool);
        }
        if (!ok) {
            reset_slab_pools_state();
            return false;
        }
    }
    return true;
}

// Sifir-OS-Heap baslatma: Tum tulip petalleri ve ilk slab banklari
// dogrudan PinnedMemoryArena (VirtualLock/mlock + pre-faulted) icinden dilimler.
[[nodiscard]] bool initialize_in_arena(void* arena_base,
                                       size_t arena_bytes,
                                       size_t initial_banks_per_pool = 16) noexcept {
    arena_backed_ = false;
    reset_slab_pools_state();
    for (auto& leases : bridge_lease_count_) {
        leases.store(0, std::memory_order_release);
    }
    for (auto& pool_leases : petal_leases_) {
        for (auto& petal_lease : pool_leases) {
            petal_lease.store(0, std::memory_order_release);
        }
    }
    if (!arena_base || initial_banks_per_pool > octulip::core::MAX_BANK_COUNT) return false;

    constexpr size_t total_petals = octulip::core::POOL_COUNT * 3;
    size_t total_slabs = 0;
    size_t total_banks = 0;
    if (size_t required = 0;
        !checked_mul_size(octulip::core::POOL_COUNT, initial_banks_per_pool, total_slabs) ||
        !checked_add_size(total_petals, total_slabs, total_banks) ||
        !checked_mul_size(total_banks, sizeof(octulip::core::BankPayload), required) ||
        arena_bytes < required) {
        return false;
    }

    heap_petal_backing_.reset();
    auto* base = static_cast<octulip::core::BankPayload*>(arena_base);
    size_t cursor = 0;

    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            auto* ptr = &base[cursor++];
            ptr->clear();
            tulips_[i].petals[j].store(ptr, std::memory_order_relaxed);
            tulips_[i].states[j].store(0, std::memory_order_relaxed);
        }
    }

    try {
        for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
            SlabPool& pool = slab_pools_[i];
            SpinGuard guard(pool.lock);
            pool.free_banks.reserve(initial_banks_per_pool);

            for (size_t b = 0; b < initial_banks_per_pool; ++b) {
                auto* ptr = &base[cursor++];
                ptr->clear();
                pool.free_banks.push_back(ptr);
            }
            pool.active_bank_count.store(0, std::memory_order_release);
            pool.capacity.store(initial_banks_per_pool, std::memory_order_release);
        }
    } catch (...) {
        reset_slab_pools_state();
        arena_backed_ = false;
        return false;
    }

    arena_backed_ = true;
    return true;
}

[[nodiscard]] bool is_arena_backed() const noexcept { return arena_backed_; }

void reset() noexcept {
    arena_backed_ = false;
    reset_slab_pools_state();
    heap_petal_backing_.reset();
    for (auto& tulip : tulips_) {
        for (int j = 0; j < 3; ++j) {
            tulip.petals[j].store(nullptr, std::memory_order_release);
            tulip.states[j].store(0, std::memory_order_release);
        }
    }
    for (auto& leases : bridge_lease_count_) {
        leases.store(0, std::memory_order_release);
    }
    for (auto& pool_leases : petal_leases_) {
        for (auto& petal_lease : pool_leases) {
            petal_lease.store(0, std::memory_order_release);
        }
    }
}

void expand_pool(uint8_t pool_id, size_t num_banks_to_add) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    SlabPool& pool = slab_pools_[pool_id];
    SpinGuard guard(pool.lock);
    (void)expand_pool_locked(pool, num_banks_to_add);
}

[[nodiscard]] octulip::core::BankPayload* grant_feed_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 0;
        if (tulip.states[i].compare_exchange_strong(expected, 1)) {
            // State 1 (Writing) artik bu thread'e ait; header.status burada guvenli.
            auto* p = tulip.petals[i].load(std::memory_order_acquire);
            p->header.status = octulip::core::BankState::Writing;
            return p;
        }
    }
    return nullptr;
}

// NOTE: Single-Producer per pool (SPSC-per-pool) convenience overload.
// Multi-producer callers sharing the same pool_id MUST use
// commit_feed(pool_id, bank, bytes) so only the caller's own slot is published.
void commit_feed(uint8_t pool_id, uint32_t bytes) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        // State 1 -> 10 (Committing) -> 2 (Ready): header yazimi yayindan ONCE biter.
        uint32_t expected = 1;
        if (tulip.states[i].compare_exchange_strong(expected, 10, std::memory_order_acq_rel)) {
            auto* p = tulip.petals[i].load(std::memory_order_acquire);
            p->header.payload_bytes = bytes;
            p->header.status = octulip::core::BankState::Ready;
            tulip.states[i].store(2, std::memory_order_release);
            return;
        }
    }
}

// Ownership-safe multi-producer commit: publishes only if `bank` matches the
// petal slot acquired by this caller via grant_feed_slot(pool_id).
bool commit_feed(uint8_t pool_id, octulip::core::BankPayload* bank, uint32_t bytes) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        if (tulip.petals[i].load(std::memory_order_acquire) != bank) continue;
        if (uint32_t expected = 1;
            tulip.states[i].compare_exchange_strong(expected, 10, std::memory_order_acq_rel)) {
            bank->header.payload_bytes = bytes;
            bank->header.status = octulip::core::BankState::Ready;
            tulip.states[i].store(2, std::memory_order_release);
            return true;
        }
        return false;
    }
    return false;
}

[[nodiscard]] octulip::core::BankPayload* grant_grain_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 2;
        if (tulip.states[i].compare_exchange_strong(expected, 3)) {
            auto* p = tulip.petals[i].load(std::memory_order_acquire);
            p->header.status = octulip::core::BankState::Reading;
            return p;
        }
    }
    return nullptr;
}

// NOTE: Single-Consumer per pool convenience overload.
// Multi-consumer callers sharing the same pool_id MUST use commit_grain(pool_id, bank).
void commit_grain(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 3;
        // State 3 -> 30 (Committing grain) -> 4 (Harvested)
        if (tulip.states[i].compare_exchange_strong(expected, 30, std::memory_order_acq_rel)) {
            auto* p = tulip.petals[i].load(std::memory_order_acquire);
            p->header.status = octulip::core::BankState::Harvested;
            tulip.states[i].store(4, std::memory_order_release);
            return;
        }
    }
}

// Ownership-safe multi-consumer commit: transitions only the slot matching `bank`.
bool commit_grain(uint8_t pool_id, octulip::core::BankPayload* bank) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        if (tulip.petals[i].load(std::memory_order_acquire) != bank) continue;
        if (uint32_t expected = 3;
            tulip.states[i].compare_exchange_strong(expected, 30, std::memory_order_acq_rel)) {
            bank->header.status = octulip::core::BankState::Harvested;
            tulip.states[i].store(4, std::memory_order_release);
            return true;
        }
        return false;
    }
    return false;
}

[[nodiscard]] octulip::core::BankPayload* grant_harvest_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 4;
        if (tulip.states[i].compare_exchange_strong(expected, 5)) {
            return tulip.petals[i].load(std::memory_order_acquire);
        }
    }
    return nullptr;
}

bool try_swap_with_neighbor(uint8_t pool_id, Tulip& tulip, int petal_idx) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT || petal_idx < 0 || petal_idx >= 3) return false;
    for (int edge = 0; edge < 3; ++edge) {
        uint8_t neighbor_pool = get_neighbor_pool(pool_id, static_cast<uint8_t>(edge));
        if (neighbor_pool >= octulip::core::POOL_COUNT) continue;
        Tulip& neighbor_tulip = tulips_[neighbor_pool];
        for (int j = 0; j < 3; ++j) {
            if (uint32_t neighbor_expected = 0;
                !neighbor_tulip.states[j].compare_exchange_strong(neighbor_expected, 6)) {
                continue;
            }
            auto* a = tulip.petals[petal_idx].load(std::memory_order_relaxed);
            auto* b = neighbor_tulip.petals[j].load(std::memory_order_relaxed);
            if (!a || !b || a == b) {
                neighbor_tulip.states[j].store(0, std::memory_order_release);
                continue;
            }
            tulip.petals[petal_idx].store(b, std::memory_order_release);
            neighbor_tulip.petals[j].store(a, std::memory_order_release);
            // Recycle the old harvested bank back to the neighbor as a clean
            // free slot; never republish stale harvested data as Ready.
            a->clear();
            a->header.status = octulip::core::BankState::Uninitialized;
            neighbor_tulip.states[j].store(0, std::memory_order_release);
            return true;
        }
    }
    return false;
}

// NOTE: Single-Harvester per pool convenience overload.
// Multi-harvester callers sharing the same pool_id MUST use release_harvest_slot(pool_id, bank).
bool release_harvest_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return false;
    if (bridge_lease_count_[pool_id].load(std::memory_order_acquire) > 0) {
        return false;
    }
    Tulip& tulip = tulips_[pool_id];

    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 5;
        if (tulip.states[i].compare_exchange_strong(expected, 6)) {
            (void)try_swap_with_neighbor(pool_id, tulip, i);
            if (auto* p = tulip.petals[i].load(std::memory_order_acquire)) {
                p->clear();
                p->header.status = octulip::core::BankState::Uninitialized;
            }
            tulip.states[i].store(0, std::memory_order_release);
            return true;
        }
    }
    return false;
}

// Ownership-safe multi-harvester release: releases only the slot matching `bank`.
bool release_harvest_slot(uint8_t pool_id, const octulip::core::BankPayload* bank) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT || !bank) return false;
    if (bridge_lease_count_[pool_id].load(std::memory_order_acquire) > 0) {
        return false;
    }
    Tulip& tulip = tulips_[pool_id];

    for (int i = 0; i < 3; ++i) {
        if (tulip.petals[i].load(std::memory_order_acquire) != bank) continue;
        if (uint32_t expected = 5;
            tulip.states[i].compare_exchange_strong(expected, 6)) {
            (void)try_swap_with_neighbor(pool_id, tulip, i);
            if (auto* p = tulip.petals[i].load(std::memory_order_acquire)) {
                p->clear();
                p->header.status = octulip::core::BankState::Uninitialized;
            }
            tulip.states[i].store(0, std::memory_order_release);
            return true;
        }
        return false;
    }
    return false;
}

// --- SLAB HAVUZ YONETIMI (Thread-Safe per-pool SpinGuard) ---
[[nodiscard]] octulip::core::BankPayload* grant_slab_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    SlabPool& pool = slab_pools_[pool_id];
    SpinGuard guard(pool.lock);
    if (pool.free_banks.empty()) {
        const size_t cap = pool.capacity.load(std::memory_order_relaxed);
        expand_pool_locked(pool, std::max(static_cast<size_t>(1), cap));
        if (pool.free_banks.empty()) return nullptr;
    }
    auto* bank = pool.free_banks.back();
    pool.free_banks.pop_back();
    pool.active_bank_count.fetch_add(1, std::memory_order_acq_rel);
    bank->header.status = octulip::core::BankState::Writing;
    return bank;
}

void return_slab_slot(uint8_t pool_id, octulip::core::BankPayload* bank) noexcept {
    if (!bank || pool_id >= octulip::core::POOL_COUNT) return;
    bank->clear();
    SlabPool& pool = slab_pools_[pool_id];
    SpinGuard guard(pool.lock);
    if (const size_t active = pool.active_bank_count.load(std::memory_order_relaxed);
        active == 0) {
        return;
    }
    pool.free_banks.push_back(bank);
    pool.active_bank_count.fetch_sub(1, std::memory_order_acq_rel);
}

[[nodiscard]] size_t slab_active_count(uint8_t pool_id) const noexcept {
    return (pool_id < octulip::core::POOL_COUNT)
        ? slab_pools_[pool_id].active_bank_count.load(std::memory_order_acquire)
        : 0;
}

[[nodiscard]] size_t slab_capacity(uint8_t pool_id) const noexcept {
    return (pool_id < octulip::core::POOL_COUNT)
        ? slab_pools_[pool_id].capacity.load(std::memory_order_acquire)
        : 0;
}

[[nodiscard]] octulip::core::BankPayload* bridge_harvest_acquire(uint8_t local_pool, uint8_t edge_idx) noexcept {
    (void)edge_idx; return grant_harvest_slot(local_pool);
}
[[nodiscard]] octulip::core::BankPayload* bridge_harvest_acquire_locked(uint8_t local_pool, uint8_t edge_idx) noexcept {
    if (local_pool >= octulip::core::POOL_COUNT) return nullptr;
    const uint32_t owner_tag = static_cast<uint32_t>(edge_idx) + 1u;
    auto& leases = bridge_lease_count_[local_pool];
    leases.fetch_add(1, std::memory_order_acq_rel);
    Tulip& tulip = tulips_[local_pool];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 4;
        if (tulip.states[i].compare_exchange_strong(
                expected, kStateBridgeLeased, std::memory_order_acq_rel)) {
            petal_leases_[local_pool][i].store(owner_tag, std::memory_order_release);
            return tulip.petals[i].load(std::memory_order_acquire);
        }
    }
    uint32_t cur = leases.load(std::memory_order_acquire);
    while (cur > 0 && !leases.compare_exchange_weak(
            cur, cur - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
        // Retry CAS until pre-incremented lease count is rolled back.
    }
    return nullptr;
}
void bridge_harvest_release(uint8_t local_pool, uint8_t edge_idx, uint64_t target_epoch) noexcept {
    (void)edge_idx; (void)target_epoch; release_harvest_slot(local_pool);
}
void bridge_harvest_release_locked(uint8_t local_pool, uint8_t edge_idx, uint64_t target_epoch) noexcept {
    (void)target_epoch;
    if (local_pool >= octulip::core::POOL_COUNT) return;
    const uint32_t owner_tag = static_cast<uint32_t>(edge_idx) + 1u;
    Tulip& tulip = tulips_[local_pool];
    for (int i = 0; i < 3; ++i) {
        if (petal_leases_[local_pool][i].load(std::memory_order_acquire) != owner_tag) {
            continue;
        }
        uint32_t expected = kStateBridgeLeased;
        if (tulip.states[i].compare_exchange_strong(
                expected, 6, std::memory_order_acq_rel)) {
            (void)try_swap_with_neighbor(local_pool, tulip, i);
            if (auto* p = tulip.petals[i].load(std::memory_order_acquire)) {
                p->clear();
                p->header.status = octulip::core::BankState::Uninitialized;
            }
            petal_leases_[local_pool][i].store(0, std::memory_order_release);
            tulip.states[i].store(0, std::memory_order_release);
            auto& leases = bridge_lease_count_[local_pool];
            uint32_t cur = leases.load(std::memory_order_acquire);
            while (cur > 0 && !leases.compare_exchange_weak(
                    cur, cur - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
                // Retry CAS until lease count is decremented or reaches zero.
            }
            return;
        }
    }
}
    [[nodiscard]] uint64_t get_feed_epoch(uint8_t pool_id) const noexcept {
        if (pool_id >= octulip::core::POOL_COUNT) return 0;
        const Tulip& tulip = tulips_[pool_id];
        uint64_t count = 0;
        for (int i = 0; i < 3; ++i) {
            const uint32_t s = tulip.states[i].load(std::memory_order_acquire);
            if (s >= 2) ++count;
        }
        return count;
    }
[[nodiscard]] uint64_t get_harvest_epoch(uint8_t pool_id) const noexcept { (void)pool_id; return 1; }
[[nodiscard]] size_t get_active_count(uint8_t pool_id) const noexcept { (void)pool_id; return 3; }
[[nodiscard]] size_t get_capacity(uint8_t pool_id) const noexcept {
    return (pool_id < octulip::core::POOL_COUNT)
        ? slab_pools_[pool_id].capacity.load(std::memory_order_acquire)
        : 0;
}
};

} // namespace octulip::supervisor
