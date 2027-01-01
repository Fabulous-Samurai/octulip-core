// genmc -rc11 verify/genmc_chase_lev.cpp
// Stateless RC11 model-checking driver mirroring core/chase_lev_deque.h
// (fixed last-element pop restoring bottom = b + 1, seq_cst fence in steal).
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <pthread.h>

constexpr std::size_t kCap = 4;
constexpr std::size_t kMask = kCap - 1;

struct ChaseLevModel {
    // Scalar atomics first so GenMC v0.20.0 NameInfo registers offset 0
    // (mirrors core/chase_lev_deque.h cache-line isolation).
    alignas(64) std::atomic<int64_t> top_{0};
    alignas(64) std::atomic<int64_t> bottom_{0};
    int64_t cached_top_{0};
    alignas(64) std::atomic<uint64_t> buffer_[kCap]{};

    bool push(uint64_t val) noexcept {
        const int64_t b = bottom_.load(std::memory_order_relaxed);
        int64_t t = cached_top_;
        if (b - t >= static_cast<int64_t>(kCap)) {
            t = top_.load(std::memory_order_acquire);
            cached_top_ = t;
            if (b - t >= static_cast<int64_t>(kCap)) return false;
        }
        buffer_[static_cast<std::size_t>(b) & kMask].store(val, std::memory_order_relaxed);
        bottom_.store(b + 1, std::memory_order_release);
        return true;
    }

    bool pop(uint64_t& out) noexcept {
        const int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
        // Release preserves C++20/RC11 release-sequence semantics (P0982R1) so
        // steal()'s bottom_.load(acquire) still synchronizes-with prior push() writes.
        bottom_.store(b, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t t = top_.load(std::memory_order_acquire);
        if (t > b) {
            bottom_.store(b + 1, std::memory_order_relaxed);
            return false;
        }
        out = buffer_[static_cast<std::size_t>(b) & kMask].load(std::memory_order_relaxed);
        if (t == b) {
            if (!top_.compare_exchange_strong(t, t + 1,
                                              std::memory_order_seq_cst,
                                              std::memory_order_relaxed)) {
                bottom_.store(b + 1, std::memory_order_relaxed);
                return false;
            }
            bottom_.store(b + 1, std::memory_order_relaxed);
        }
        return true;
    }

    bool steal(uint64_t& out) noexcept {
        int64_t t = top_.load(std::memory_order_acquire);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const int64_t b = bottom_.load(std::memory_order_acquire);
        if (t >= b) return false;
        out = buffer_[static_cast<std::size_t>(t) & kMask].load(std::memory_order_relaxed);
        if (!top_.compare_exchange_strong(t, t + 1,
                                          std::memory_order_seq_cst,
                                          std::memory_order_relaxed)) {
            return false;
        }
        return true;
    }
};

constexpr uint64_t kItem1 = 1;
constexpr uint64_t kItem2 = 2;

ChaseLevModel dq;
std::atomic<int> seen1{0};
std::atomic<int> seen2{0};

void record_item(uint64_t v) noexcept {
    assert(v == kItem1 || v == kItem2);
    if (v == kItem1) {
        seen1.fetch_add(1, std::memory_order_relaxed);
    } else {
        seen2.fetch_add(1, std::memory_order_relaxed);
    }
}

void* owner_thread(void*) {
    uint64_t v = 0;
    // Empty-pop-then-push recovery: bottom transitions 0 -> -1 -> 0 before push.
    assert(!dq.pop(v));
    assert(dq.push(kItem1));
    if (dq.pop(v)) record_item(v);
    assert(dq.push(kItem2));
    if (dq.pop(v)) record_item(v);
    return nullptr;
}

void* thief_thread(void*) {
    uint64_t v = 0;
    if (dq.steal(v)) record_item(v);
    if (dq.steal(v)) record_item(v);
    return nullptr;
}

int main() {
    pthread_t owner, thief1, thief2;
    assert(pthread_create(&owner, nullptr, owner_thread, nullptr) == 0);
    assert(pthread_create(&thief1, nullptr, thief_thread, nullptr) == 0);
    assert(pthread_create(&thief2, nullptr, thief_thread, nullptr) == 0);
    assert(pthread_join(owner, nullptr) == 0);
    assert(pthread_join(thief1, nullptr) == 0);
    assert(pthread_join(thief2, nullptr) == 0);

    // UniqueHandover: each pushed item must be handed over at most once,
    // and together owner + thieves must consume both (zero loss, zero dup).
    const int c1 = seen1.load(std::memory_order_relaxed);
    const int c2 = seen2.load(std::memory_order_relaxed);
    assert(c1 <= 1 && c2 <= 1);
    // Drain any item thieves observed as empty before owner's push.
    uint64_t rem = 0;
    while (dq.pop(rem)) record_item(rem);
    assert(seen1.load(std::memory_order_relaxed) == 1);
    assert(seen2.load(std::memory_order_relaxed) == 1);
    return 0;
}
