#pragma once

// ============================================================================
// include/telemetry/seqlock.hpp — Octulip v2.4.0
// Lock-free, allocation-free, cache-line isolated 1W-NR Seqlock<T>
//
// Ideal for broadcasting the latest immutable snapshot (e.g.
// OctulipTelemetrySnapshot, LOB BBO) from a single producer (P-core or E-core
// aggregator) to any number of readers (Tracy, WS bridge, dashboard, watchdog)
// without queuing, blocking, or torn reads.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define OCTULIP_SEQLOCK_PAUSE() _mm_pause()
#elif defined(__aarch64__) || defined(_M_ARM64)
#define OCTULIP_SEQLOCK_PAUSE() __asm__ volatile("yield" ::: "memory")
#else
#define OCTULIP_SEQLOCK_PAUSE() ((void)0)
#endif

namespace octulip::telemetry {

template <typename T>
class Seqlock {
  static_assert(std::is_trivially_copyable_v<T>,
                "Seqlock<T> requires a trivially copyable POD type");
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                "Seqlock<T> requires lock-free 64-bit atomics");

  static constexpr std::size_t kWordCount =
      (sizeof(T) + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t);

  alignas(64) std::atomic<uint64_t> seq_{0};
  alignas(64) std::atomic<uint64_t> words_[kWordCount]{};

  void store_payload(const T &value) noexcept {
    std::uint64_t buf[kWordCount]{};
    std::memcpy(buf, &value, sizeof(T));
    for (std::size_t i = 0; i < kWordCount; ++i) {
      words_[i].store(buf[i], std::memory_order_relaxed);
    }
  }

  [[nodiscard]] T load_payload() const noexcept {
    std::uint64_t buf[kWordCount]{};
    for (std::size_t i = 0; i < kWordCount; ++i) {
      buf[i] = words_[i].load(std::memory_order_relaxed);
    }
    T out{};
    std::memcpy(&out, buf, sizeof(T));
    return out;
  }

public:
  Seqlock() noexcept = default;
  explicit Seqlock(const T &initial) noexcept { store_payload(initial); }

  Seqlock(const Seqlock &) = delete;
  Seqlock &operator=(const Seqlock &) = delete;

  // Single-writer only. Lock-free, zero heap allocation.
  // Zero-UB under C++20/26 memory model (atomic words + release/acquire fences).
  void publish(const T &value) noexcept {
    const uint64_t s = seq_.load(std::memory_order_relaxed);
    // Odd version marks write-in-progress.
    seq_.store(s + 1ULL, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    store_payload(value);
    // Even version publishes completed snapshot.
    seq_.store(s + 2ULL, std::memory_order_release);
  }

  // Non-blocking single attempt. Returns true only if snapshot is consistent.
  [[nodiscard]] bool try_read(T &out) const noexcept {
    const uint64_t s1 = seq_.load(std::memory_order_acquire);
    if ((s1 & 1ULL) != 0ULL) {
      return false; // Writer in progress
    }
    const T tmp = load_payload();
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t s2 = seq_.load(std::memory_order_relaxed);
    if (s1 == s2) {
      out = tmp;
      return true;
    }
    return false;
  }

  // Wait-free-ish bounded spin read returning a guaranteed consistent snapshot.
  [[nodiscard]] T read() const noexcept {
    T out{};
    while (!try_read(out)) {
      OCTULIP_SEQLOCK_PAUSE();
    }
    return out;
  }

  [[nodiscard]] uint64_t sequence() const noexcept {
    return seq_.load(std::memory_order_acquire);
  }
};

} // namespace octulip::telemetry

#undef OCTULIP_SEQLOCK_PAUSE
