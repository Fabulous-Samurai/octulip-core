// genmc -rc11 verify/genmc_seqlock.cpp
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

struct Payload {
    uint64_t words[4];
};
static_assert(sizeof(Payload) == 32);

class Seqlock {
    static constexpr std::size_t kWords = 4;

    alignas(64) std::atomic<uint64_t> seq_{0};
    alignas(64) std::array<std::atomic<uint64_t>, kWords> words_;

public:
    Seqlock() noexcept {
        for (std::size_t i = 0; i < kWords; ++i)
            words_[i].store(0, std::memory_order_relaxed);
    }

    void write(const Payload& value) noexcept {
        const uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWords; ++i)
            words_[i].store(value.words[i], std::memory_order_relaxed);
        seq_.store(s + 2, std::memory_order_release);
    }

    bool read(Payload& out) const noexcept {
        const uint64_t s1 = seq_.load(std::memory_order_acquire);
        if (s1 & 1u) return false;
        uint64_t snapshot[kWords];
        for (std::size_t i = 0; i < kWords; ++i)
            snapshot[i] = words_[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s2 = seq_.load(std::memory_order_relaxed);
        if (s1 != s2) return false;
        for (std::size_t i = 0; i < kWords; ++i)
            out.words[i] = snapshot[i];
        return true;
    }
};

constexpr uint64_t kMarker = 0x5EED1234ULL;

Seqlock seqlock;

void* writer(void*) {
    Payload value;
    for (std::size_t i = 0; i < 4; ++i) value.words[i] = kMarker;
    seqlock.write(value);
    return nullptr;
}

void* reader(void*) {
    Payload value;
    if (seqlock.read(value)) {
        const uint64_t first = value.words[0];
        assert(first == 0 || first == kMarker);
        for (std::size_t i = 1; i < 4; ++i)
            assert(value.words[i] == first);
    }
    return nullptr;
}

int main() {
    pthread_t w, r;
    assert(pthread_create(&w, nullptr, writer, nullptr) == 0);
    assert(pthread_create(&r, nullptr, reader, nullptr) == 0);
    assert(pthread_join(w, nullptr) == 0);
    assert(pthread_join(r, nullptr) == 0);
    return 0;
}
