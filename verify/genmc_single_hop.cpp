// genmc -rc11 verify/genmc_single_hop.cpp
// Verifies the 56B Single-Hop Inline-Turn SPSC ring (SingleHopRing<T>):
// 2 slots, 4 items (two full ring generations), word-by-word atomic relaxed
// payload inside the turn acquire/release bracket.
// Zero dynamic global constructors (@llvm.global_ctors=0).
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

namespace {

constexpr std::size_t kCapacity = 2;
constexpr std::size_t kMask = kCapacity - 1;
constexpr unsigned int kShift = 1; // countr_zero(2)
constexpr std::size_t kWords = 7;  // 56 bytes
constexpr std::size_t kItems = 4;

static_assert((kCapacity & (kCapacity - 1)) == 0);
static_assert(kWords * sizeof(uint64_t) == 56);

struct alignas(64) Slot {
    std::atomic<uint64_t> turn{0}; // even = producer owns, odd = consumer owns
    std::array<std::atomic<uint64_t>, kWords> words{};
};
static_assert(sizeof(Slot) == 64 && alignof(Slot) == 64);

using Payload56 = std::array<uint64_t, kWords>;

struct SingleHopModel {
    std::array<Slot, kCapacity> slots{};
    alignas(64) uint64_t prod_seq{0};
    alignas(64) uint64_t cons_seq{0};

    bool push(const Payload56& value) noexcept {
        const uint64_t seq = prod_seq;
        const std::size_t idx = static_cast<std::size_t>(seq) & kMask;
        const uint64_t expected = (seq >> kShift) << 1U;
        Slot& slot = slots[idx];
        if (slot.turn.load(std::memory_order_acquire) != expected) {
            return false;
        }
        for (std::size_t i = 0; i < kWords; ++i) {
            slot.words[i].store(value[i], std::memory_order_relaxed);
        }
        slot.turn.store(expected + 1ULL, std::memory_order_release);
        prod_seq = seq + 1ULL;
        return true;
    }

    bool pop(Payload56& out) noexcept {
        const uint64_t seq = cons_seq;
        const std::size_t idx = static_cast<std::size_t>(seq) & kMask;
        const uint64_t expected = ((seq >> kShift) << 1U) + 1ULL;
        Slot& slot = slots[idx];
        if (slot.turn.load(std::memory_order_acquire) != expected) {
            return false;
        }
        for (std::size_t i = 0; i < kWords; ++i) {
            out[i] = slot.words[i].load(std::memory_order_relaxed);
        }
        slot.turn.store(expected + 1ULL, std::memory_order_release);
        cons_seq = seq + 1ULL;
        return true;
    }
};

constexpr uint64_t kItemBase[kItems] = {
    0xA5A5000000000000ULL,
    0xB6B6000000000000ULL,
    0xC7C7000000000000ULL,
    0xD8D8000000000000ULL,
};

SingleHopModel g_ring;

void check_item(const Payload56& value, std::size_t idx) {
    for (std::size_t i = 0; i < value.size(); ++i) {
        assert(value[i] == (kItemBase[idx] | i));
    }
}

void* producer(void*) {
    std::size_t item = 0;
    for (std::size_t step = 0; step < kItems && item < kItems; ++step) {
        Payload56 value{};
        for (std::size_t i = 0; i < value.size(); ++i) {
            value[i] = kItemBase[item] | i;
        }
        if (g_ring.push(value)) {
            ++item;
        }
    }
    return nullptr;
}

void* consumer(void*) {
    std::size_t expected = 0;
    for (std::size_t step = 0; step < kItems && expected < kItems; ++step) {
        Payload56 value{};
        if (g_ring.pop(value)) {
            check_item(value, expected);
            ++expected;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    pthread_t p, c;
    assert(pthread_create(&p, nullptr, producer, nullptr) == 0);
    assert(pthread_create(&c, nullptr, consumer, nullptr) == 0);
    assert(pthread_join(p, nullptr) == 0);
    assert(pthread_join(c, nullptr) == 0);
    return 0;
}
