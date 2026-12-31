// genmc -rc11 verify/genmc_spsc.cpp
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

template <std::size_t PayloadBytes>
class SpscRing {
    static_assert(PayloadBytes % sizeof(uint64_t) == 0);
    static constexpr std::size_t kWords = PayloadBytes / sizeof(uint64_t);
    static constexpr std::size_t kCapacity = 2;
    static_assert((kCapacity & (kCapacity - 1)) == 0);
    static constexpr std::size_t kMask = kCapacity - 1;

    struct Slot {
        std::array<std::atomic<uint64_t>, kWords> words{};
    };

    alignas(64) std::array<Slot, kCapacity> slots_{};
    alignas(64) std::atomic<uint64_t> tail_{0};
    alignas(64) uint64_t cached_head_{0};
    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) uint64_t cached_tail_{0};

public:
    using Payload = std::array<uint64_t, kWords>;

    bool push(const Payload& value) noexcept {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - cached_head_ >= kCapacity) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ >= kCapacity) return false;
        }
        Slot& slot = slots_[tail & kMask];
        for (std::size_t i = 0; i < kWords; ++i)
            slot.words[i].store(value[i], std::memory_order_relaxed);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool pop(Payload& out) noexcept {
        const uint64_t head = head_.load(std::memory_order_relaxed);
        if (head == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) return false;
        }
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

constexpr uint64_t kItemBase[3] = {
    0xA5A5000000000000ULL,
    0xB6B6000000000000ULL,
    0xC7C7000000000000ULL,
};

Ring64 ring;

void check_item(const Payload64& value, std::size_t idx) {
    for (std::size_t i = 0; i < value.size(); ++i)
        assert(value[i] == (kItemBase[idx] | i));
}

void* producer(void*) {
    for (std::size_t item = 0; item < 3; ++item) {
        Payload64 value;
        for (std::size_t i = 0; i < value.size(); ++i)
            value[i] = kItemBase[item] | i;
        // 3rd push exercises cached_head_ wrap-around refresh against consumer head_.
        if (!ring.push(value)) break;
    }
    return nullptr;
}

void* consumer(void*) {
    std::size_t expected = 0;
    for (std::size_t attempt = 0; attempt < 3; ++attempt) {
        Payload64 value;
        if (ring.pop(value)) {
            check_item(value, expected);
            ++expected;
        }
    }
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
