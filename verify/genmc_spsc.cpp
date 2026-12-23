// genmc -rc11 verify/genmc_spsc.cpp
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

extern "C" void __VERIFIER_assume(int);

template <std::size_t PayloadBytes>
class SpscRing {
    static_assert(PayloadBytes % sizeof(uint64_t) == 0);
    static constexpr std::size_t kWords = PayloadBytes / sizeof(uint64_t);
    static constexpr std::size_t kCapacity = 4;
    static_assert((kCapacity & (kCapacity - 1)) == 0);
    static constexpr std::size_t kMask = kCapacity - 1;

    struct Slot {
        std::array<std::atomic<uint64_t>, kWords> words;

        Slot() noexcept {
            for (auto& word : words) word.store(0, std::memory_order_relaxed);
        }
    };

    alignas(64) std::array<Slot, kCapacity> slots_{};
    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};

public:
    using Payload = std::array<uint64_t, kWords>;

    bool push(const Payload& value) noexcept {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        const uint64_t head = head_.load(std::memory_order_acquire);
        if (tail - head >= kCapacity) return false;
        Slot& slot = slots_[tail & kMask];
        for (std::size_t i = 0; i < kWords; ++i)
            slot.words[i].store(value[i], std::memory_order_relaxed);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool pop(Payload& out) noexcept {
        const uint64_t head = head_.load(std::memory_order_relaxed);
        const uint64_t tail = tail_.load(std::memory_order_acquire);
        if (head == tail) return false;
        Slot& slot = slots_[head & kMask];
        for (std::size_t i = 0; i < kWords; ++i)
            out[i] = slot.words[i].load(std::memory_order_relaxed);
        head_.store(head + 1, std::memory_order_release);
        return true;
    }
};

using Ring64 = SpscRing<64>;
using Payload64 = Ring64::Payload;
static_assert(sizeof(Payload64) == 64);

constexpr uint64_t kExpected[8] = {
    0xA5A5000000000000ULL, 0xA5A5000000000001ULL, 0xA5A5000000000002ULL, 0xA5A5000000000003ULL,
    0xA5A5000000000004ULL, 0xA5A5000000000005ULL, 0xA5A5000000000006ULL, 0xA5A5000000000007ULL,
};

Ring64 ring;

void* producer(void*) {
    Payload64 value{};
    for (std::size_t i = 0; i < value.size(); ++i) value[i] = kExpected[i];
    __VERIFIER_assume(ring.push(value));
    return nullptr;
}

void* consumer(void*) {
    Payload64 value{};
    __VERIFIER_assume(ring.pop(value));
    for (std::size_t i = 0; i < value.size(); ++i)
        assert(value[i] == kExpected[i]);
    return nullptr;
}

int main() {
    pthread_t p, c;
    assert(pthread_create(&p, nullptr, producer, nullptr) == 0);
    assert(pthread_create(&c, nullptr, consumer, nullptr) == 0);
    assert(pthread_join(p, nullptr) == 0);
    assert(pthread_join(c, nullptr) == 0);
    return 0;
}
