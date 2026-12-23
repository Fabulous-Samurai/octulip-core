// genmc -rc11 verify/genmc_seqlock.cpp
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <pthread.h>
#include <type_traits>

template <typename T>
class Seqlock {
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(sizeof(T) % sizeof(uint64_t) == 0);
    static constexpr std::size_t kWords = sizeof(T) / sizeof(uint64_t);

    alignas(64) std::atomic<uint64_t> seq_{0};
    alignas(64) std::array<std::atomic<uint64_t>, kWords> words_{};

public:
    Seqlock() noexcept {
        for (auto& word : words_) word.store(0, std::memory_order_relaxed);
    }

    void write(const T& value) noexcept {
        std::array<uint64_t, kWords> snapshot{};
        std::memcpy(snapshot.data(), &value, sizeof(T));
        const uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWords; ++i)
            words_[i].store(snapshot[i], std::memory_order_relaxed);
        seq_.store(s + 2, std::memory_order_release);
    }

    bool read(T& out) const noexcept {
        const uint64_t s1 = seq_.load(std::memory_order_acquire);
        if (s1 & 1u) return false;
        std::array<uint64_t, kWords> snapshot{};
        for (std::size_t i = 0; i < kWords; ++i)
            snapshot[i] = words_[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s2 = seq_.load(std::memory_order_relaxed);
        if (s1 != s2) return false;
        std::memcpy(&out, snapshot.data(), sizeof(T));
        return true;
    }
};

struct Payload {
    uint64_t words[4];
};
static_assert(sizeof(Payload) == 32);

constexpr uint64_t kMarker = 0x5EED1234ULL;

Seqlock<Payload> seqlock;

void* writer(void*) {
    Payload value{};
    for (uint64_t& word : value.words) word = kMarker;
    seqlock.write(value);
    return nullptr;
}

void* reader(void*) {
    Payload value{};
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
