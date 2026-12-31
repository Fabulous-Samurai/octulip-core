// genmc -rc11 verify/genmc_spsc_tulip.cpp
// Verifies the RMW-free (0-CAS) SpscTulipSupervisor 3-stage pipeline
// (Feed -> Grain -> Harvest) across 3 threads with 4 items wrapping around
// 3 dedicated PetalSlots. Zero dynamic global constructors (@llvm.global_ctors=0).
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

namespace {

constexpr std::size_t kPetals = 3;
constexpr std::size_t kItems = 4;

struct alignas(64) Bank {
    std::atomic<uint64_t> seq{0};
    std::atomic<uint64_t> payload{0};
};

struct alignas(64) PetalSlot {
    std::atomic<uint32_t> state{0};
};

struct SpscTulipModel {
    std::array<PetalSlot, kPetals> slots{};
    std::array<Bank, kPetals> banks{};
    alignas(64) uint8_t feed_cursor{0};
    alignas(64) uint8_t grain_cursor{0};
    alignas(64) uint8_t harvest_cursor{0};

    static constexpr uint8_t next(uint8_t i) noexcept {
        return static_cast<uint8_t>(i == 2 ? 0 : i + 1);
    }

    bool try_feed(uint64_t seq) noexcept {
        const uint8_t idx = feed_cursor;
        if (slots[idx].state.load(std::memory_order_acquire) != 0u) return false;
        slots[idx].state.store(1u, std::memory_order_relaxed);
        banks[idx].seq.store(seq, std::memory_order_relaxed);
        banks[idx].payload.store(seq ^ 0xA5A5000000000000ULL, std::memory_order_relaxed);
        feed_cursor = next(idx);
        slots[idx].state.store(2u, std::memory_order_release);
        return true;
    }

    bool try_grain(uint64_t expected_seq) noexcept {
        const uint8_t idx = grain_cursor;
        if (slots[idx].state.load(std::memory_order_acquire) != 2u) return false;
        slots[idx].state.store(3u, std::memory_order_relaxed);
        const uint64_t got_seq = banks[idx].seq.load(std::memory_order_relaxed);
        const uint64_t got_pay = banks[idx].payload.load(std::memory_order_relaxed);
        assert(got_seq == expected_seq);
        assert(got_pay == (expected_seq ^ 0xA5A5000000000000ULL));
        banks[idx].payload.store(got_pay + 1u, std::memory_order_relaxed);
        grain_cursor = next(idx);
        slots[idx].state.store(4u, std::memory_order_release);
        return true;
    }

    bool try_harvest(uint64_t expected_seq) noexcept {
        const uint8_t idx = harvest_cursor;
        if (slots[idx].state.load(std::memory_order_acquire) != 4u) return false;
        slots[idx].state.store(5u, std::memory_order_relaxed);
        const uint64_t got_seq = banks[idx].seq.load(std::memory_order_relaxed);
        const uint64_t got_pay = banks[idx].payload.load(std::memory_order_relaxed);
        assert(got_seq == expected_seq);
        assert(got_pay == ((expected_seq ^ 0xA5A5000000000000ULL) + 1u));
        banks[idx].seq.store(0u, std::memory_order_relaxed);
        banks[idx].payload.store(0u, std::memory_order_relaxed);
        harvest_cursor = next(idx);
        slots[idx].state.store(0u, std::memory_order_release);
        return true;
    }
};

SpscTulipModel g_tulip;

void* feed_thread(void*) {
    uint64_t seq = 1;
    for (std::size_t step = 0; step < kItems && seq <= kItems; ++step) {
        if (g_tulip.try_feed(seq)) ++seq;
    }
    return nullptr;
}

void* grain_thread(void*) {
    uint64_t seq = 1;
    for (std::size_t step = 0; step < kItems && seq <= kItems; ++step) {
        if (g_tulip.try_grain(seq)) ++seq;
    }
    return nullptr;
}

void* harvest_thread(void*) {
    uint64_t seq = 1;
    for (std::size_t step = 0; step < kItems && seq <= kItems; ++step) {
        if (g_tulip.try_harvest(seq)) ++seq;
    }
    return nullptr;
}

} // namespace

int main() {
    pthread_t tf, tg, th;
    assert(pthread_create(&tf, nullptr, feed_thread, nullptr) == 0);
    assert(pthread_create(&tg, nullptr, grain_thread, nullptr) == 0);
    assert(pthread_create(&th, nullptr, harvest_thread, nullptr) == 0);
    assert(pthread_join(tf, nullptr) == 0);
    assert(pthread_join(tg, nullptr) == 0);
    assert(pthread_join(th, nullptr) == 0);
    return 0;
}
