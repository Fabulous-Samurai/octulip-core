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
    struct Tulip {
        std::array<octulip::core::BankPayload*, 3> petals{{nullptr, nullptr, nullptr}};
        alignas(64) std::array<std::atomic<uint32_t>, 3> states{{0, 0, 0}};
    };

    std::array<Tulip, octulip::core::POOL_COUNT> tulips_{};
    std::unique_ptr<octulip::core::BankPayload[]> heap_petal_backing_;
    std::array<std::atomic<uint32_t>, octulip::core::POOL_COUNT> bridge_lease_count_{};

struct SlabPool {
    std::vector<std::unique_ptr<octulip::core::BankPayload[]>> slabs;
    std::vector<octulip::core::BankPayload*> free_banks;
    size_t active_bank_count{0};
    size_t capacity{0};
};
std::array<SlabPool, octulip::core::POOL_COUNT> slab_pools_{};
bool arena_backed_{false};

public:
OctahedralMemorySupervisor() = default;

// Standart baslatma (geriye uyumlu: OS heap uzerinden tahsis)
[[nodiscard]] bool initialize(size_t initial_banks_per_pool = 3) noexcept {
    arena_backed_ = false;
    const size_t total_petals = octulip::core::POOL_COUNT * 3;
    heap_petal_backing_ = std::make_unique<octulip::core::BankPayload[]>(total_petals);

    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            auto* ptr = &heap_petal_backing_[i * 3 + j];
            ptr->clear();
            tulips_[i].petals[j] = ptr;
            tulips_[i].states[j].store(0, std::memory_order_relaxed);
        }
    }
    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        expand_pool(static_cast<uint8_t>(i), initial_banks_per_pool);
    }
    return true;
}

// Sifir-OS-Heap baslatma: Tum tulip petalleri ve ilk slab banklari
// dogrudan PinnedMemoryArena (VirtualLock/mlock + pre-faulted) icinden dilimler.
[[nodiscard]] bool initialize_in_arena(void* arena_base,
                                       size_t arena_bytes,
                                       size_t initial_banks_per_pool = 16) noexcept {
    if (!arena_base) return false;

    const size_t total_petals = octulip::core::POOL_COUNT * 3;
    const size_t total_slabs  = octulip::core::POOL_COUNT * initial_banks_per_pool;
    if (const size_t required = (total_petals + total_slabs) * sizeof(octulip::core::BankPayload); arena_bytes < required) return false;

    heap_petal_backing_.reset();
    auto* base = static_cast<octulip::core::BankPayload*>(arena_base);
    size_t cursor = 0;

    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            auto* ptr = &base[cursor++];
            ptr->clear();
            tulips_[i].petals[j] = ptr;
            tulips_[i].states[j].store(0, std::memory_order_relaxed);
        }
    }

    for (size_t i = 0; i < octulip::core::POOL_COUNT; ++i) {
        SlabPool& pool = slab_pools_[i];
        pool.slabs.clear();
        pool.free_banks.clear();
        pool.active_bank_count = 0;
        pool.capacity = initial_banks_per_pool;
        pool.free_banks.reserve(initial_banks_per_pool);

        for (size_t b = 0; b < initial_banks_per_pool; ++b) {
            auto* ptr = &base[cursor++];
            ptr->clear();
            pool.free_banks.push_back(ptr);
        }
    }

    arena_backed_ = true;
    return true;
}

[[nodiscard]] bool is_arena_backed() const noexcept { return arena_backed_; }

void expand_pool(uint8_t pool_id, size_t num_banks_to_add) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    SlabPool& pool = slab_pools_[pool_id];
    if (pool.capacity + num_banks_to_add > octulip::core::MAX_BANK_COUNT) return;

    auto new_slab = std::make_unique<octulip::core::BankPayload[]>(num_banks_to_add);
    for (size_t i = 0; i < num_banks_to_add; ++i) {
        new_slab[i].clear();
        pool.free_banks.push_back(&new_slab[i]);
    }
    pool.slabs.push_back(std::move(new_slab));
    pool.capacity += num_banks_to_add;
}

[[nodiscard]] octulip::core::BankPayload* grant_feed_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 0;
        if (tulip.states[i].compare_exchange_strong(expected, 1)) {
            // State 1 (Writing) artik bu thread'e ait; header.status burada guvenli.
            tulip.petals[i]->header.status = octulip::core::BankState::Writing;
            return tulip.petals[i];
        }
    }
    return nullptr;
}

void commit_feed(uint8_t pool_id, uint32_t bytes) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        // State 1 -> 10 (Committing) -> 2 (Ready): header yazimi yayindan ONCE biter.
        uint32_t expected = 1;
        if (tulip.states[i].compare_exchange_strong(expected, 10, std::memory_order_acq_rel)) {
            tulip.petals[i]->header.payload_bytes = bytes;
            tulip.petals[i]->header.status = octulip::core::BankState::Ready;
            tulip.states[i].store(2, std::memory_order_release);
            return;
        }
    }
}

[[nodiscard]] octulip::core::BankPayload* grant_grain_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 2;
        if (tulip.states[i].compare_exchange_strong(expected, 3)) {
            tulip.petals[i]->header.status = octulip::core::BankState::Reading;
            return tulip.petals[i];
        }
    }
    return nullptr;
}

void commit_grain(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 3;
        // State 3 -> 30 (Committing grain) -> 4 (Harvested)
        if (tulip.states[i].compare_exchange_strong(expected, 30, std::memory_order_acq_rel)) {
            tulip.petals[i]->header.status = octulip::core::BankState::Harvested;
            tulip.states[i].store(4, std::memory_order_release);
            return;
        }
    }
}

[[nodiscard]] octulip::core::BankPayload* grant_harvest_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    Tulip& tulip = tulips_[pool_id];
    for (int i = 0; i < 3; ++i) {
        uint32_t expected = 4;
        if (tulip.states[i].compare_exchange_strong(expected, 5)) {
            return tulip.petals[i];
        }
    }
    return nullptr;
}

bool try_swap_with_neighbor(uint8_t pool_id, Tulip& tulip, int petal_idx) noexcept {
    for (int edge = 0; edge < 3; ++edge) {
        uint8_t neighbor_pool = get_neighbor_pool(pool_id, static_cast<uint8_t>(edge));
        Tulip& neighbor_tulip = tulips_[neighbor_pool];
        for (int j = 0; j < 3; ++j) {
            uint32_t neighbor_expected = 0;
            if (neighbor_tulip.states[j].compare_exchange_strong(neighbor_expected, 6)) {
                std::swap(tulip.petals[petal_idx], neighbor_tulip.petals[j]);
                neighbor_tulip.petals[j]->header.status = octulip::core::BankState::Ready;
                neighbor_tulip.states[j].store(2, std::memory_order_release);
                return true;
            }
        }
    }
    return false;
}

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
            tulip.petals[i]->clear();
            tulip.petals[i]->header.status = octulip::core::BankState::Uninitialized;
            tulip.states[i].store(0, std::memory_order_release);
            return true;
        }
    }
    return false;
}

// --- SLAB HAVUZ YONETIMI ---
[[nodiscard]] octulip::core::BankPayload* grant_slab_slot(uint8_t pool_id) noexcept {
    if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
    SlabPool& pool = slab_pools_[pool_id];
    if (pool.free_banks.empty()) {
        expand_pool(pool_id, std::max(static_cast<size_t>(1), pool.capacity));
        if (pool.free_banks.empty()) return nullptr;
    }
    auto* bank = pool.free_banks.back();
    pool.free_banks.pop_back();
    pool.active_bank_count++;
    bank->header.status = octulip::core::BankState::Writing;
    return bank;
}

void return_slab_slot(uint8_t pool_id, octulip::core::BankPayload* bank) noexcept {
    if (!bank || pool_id >= octulip::core::POOL_COUNT) return;
    bank->clear();
    slab_pools_[pool_id].free_banks.push_back(bank);
    slab_pools_[pool_id].active_bank_count--;
}

[[nodiscard]] size_t slab_active_count(uint8_t pool_id) const noexcept {
    return (pool_id < octulip::core::POOL_COUNT) ? slab_pools_[pool_id].active_bank_count : 0;
}

[[nodiscard]] size_t slab_capacity(uint8_t pool_id) const noexcept {
    return (pool_id < octulip::core::POOL_COUNT) ? slab_pools_[pool_id].capacity : 0;
}

[[nodiscard]] octulip::core::BankPayload* bridge_harvest_acquire(uint8_t local_pool, uint8_t edge_idx) noexcept {
    (void)edge_idx; return grant_harvest_slot(local_pool);
}
    [[nodiscard]] octulip::core::BankPayload* bridge_harvest_acquire_locked(uint8_t local_pool, uint8_t edge_idx) noexcept {
        (void)edge_idx;
        if (local_pool >= octulip::core::POOL_COUNT) return nullptr;
        auto* bank = grant_harvest_slot(local_pool);
        if (bank != nullptr) {
            bridge_lease_count_[local_pool].fetch_add(1, std::memory_order_acq_rel);
        }
        return bank;
    }
void bridge_harvest_release(uint8_t local_pool, uint8_t edge_idx, uint64_t target_epoch) noexcept {
    (void)edge_idx; (void)target_epoch; release_harvest_slot(local_pool);
}
    void bridge_harvest_release_locked(uint8_t local_pool, uint8_t edge_idx, uint64_t target_epoch) noexcept {
        (void)edge_idx; (void)target_epoch;
        if (local_pool >= octulip::core::POOL_COUNT) return;
        auto& leases = bridge_lease_count_[local_pool];
        uint32_t cur = leases.load(std::memory_order_acquire);
        while (cur > 0 && !leases.compare_exchange_weak(
                cur, cur - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            // Retry CAS until lease count is decremented or reaches zero.
        }
        release_harvest_slot(local_pool);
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
    return (pool_id < octulip::core::POOL_COUNT) ? slab_pools_[pool_id].capacity : 0;
}
};

} // namespace octulip::supervisor
