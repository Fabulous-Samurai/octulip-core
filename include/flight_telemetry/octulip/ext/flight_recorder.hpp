#pragma once

// ============================================================================
// include/flight_telemetry/octulip/ext/flight_recorder.hpp
// Octulip v2.6 — Zero-alloc hot-path flight telemetry recorder:
//   Hot Core  : Fixed SpscRing<TelemetrySample, RingCap> (0 alloc, 0 syscall)
//   Cold Core : ColdArena (PagedBumpArena) -> BufferShieldArena (%85 HWM)
//               -> FrozenArena (PAGE_READONLY / PROT_READ const FrozenView*)
// Promoted from private extension to public octulip-core per ADR-0003.
// ============================================================================

#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/telemetry_sample.hpp"
#include "memory/tiered_memory.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace octulip::ext::flight {

// Fixed-capacity, allocation-free SPSC ring using cached producer/consumer
// indices.
template <typename T, std::size_t Capacity>
  requires(Capacity >= 2 && std::has_single_bit(Capacity) &&
           std::is_trivially_copyable_v<T>)
class FixedSpscRing {
  static_assert(Capacity >= 2,
                "FixedSpscRing requires capacity of at least 2");
  static constexpr std::size_t kMask = Capacity - 1ULL;
  alignas(64) std::atomic<uint64_t> head_{0};
  uint64_t cached_tail_{0};
  alignas(64) std::atomic<uint64_t> tail_{0};
  uint64_t cached_head_{0};
  alignas(64) std::array<T, Capacity> buffer_{};

public:
  FixedSpscRing() noexcept = default;

  [[nodiscard]] static constexpr std::size_t capacity() noexcept {
    return Capacity;
  }

  [[nodiscard]] bool try_push(const T &value) noexcept {
    const uint64_t t = tail_.load(std::memory_order_relaxed);
    const uint64_t next = (t + 1ULL) & kMask;
    if (next == cached_head_) [[unlikely]] {
      cached_head_ = head_.load(std::memory_order_acquire);
      if (next == cached_head_)
        return false;
    }
    buffer_[t] = value;
    tail_.store(next, std::memory_order_release);
    return true;
  }

  [[nodiscard]] bool try_pop(T &out) noexcept {
    const uint64_t h = head_.load(std::memory_order_relaxed);
    if (h == cached_tail_) [[unlikely]] {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if (h == cached_tail_)
        return false;
    }
    out = buffer_[h];
    head_.store((h + 1ULL) & kMask, std::memory_order_release);
    return true;
  }
};

template <std::size_t RingCapacity = 4096, std::size_t ChunkBytes = 4096,
          std::size_t NumChunks = 16, std::size_t ShieldPercent = 50,
          std::size_t FrozenSlots = 16>
class FlightRecorder {
public:
  using RingType = FixedSpscRing<TelemetrySample, RingCapacity>;
  using ColdType =
      memory::PagedBumpArena<ChunkBytes, NumChunks, ShieldPercent, 64>;
  using FrozenType = memory::FrozenArena<FrozenSlots>;

private:
  static constexpr std::size_t kRingMask = RingCapacity - 1ULL;
  RingType ring_{};
  // Always-overwriting black-box tail ring: preserves crash-adjacent window
  // even when the cold-drain SPSC ring overflows.
  alignas(64) std::array<TelemetrySample, RingCapacity> blackbox_ring_{};
  alignas(64) std::atomic<uint64_t> blackbox_seq_{0};
  ColdType cold_{};
  FrozenType frozen_{};
  std::atomic<uint64_t> sent_{0};
  std::atomic<uint64_t> persisted_{0};
  std::atomic<uint64_t> dropped_{0};

public:
  FlightRecorder() noexcept = default;
  FlightRecorder(const FlightRecorder &) = delete;
  FlightRecorder &operator=(const FlightRecorder &) = delete;

  // Hot-path (SPSC single-producer for both ring_ and blackbox_ring_):
  // zero heap allocations, zero syscalls, lock-free SPSC enqueue plus
  // unconditional overwrite into the black-box crash tail ring.
  [[nodiscard]] bool record(const TelemetrySample &sample) noexcept {
    const uint64_t bb_seq = blackbox_seq_.load(std::memory_order_relaxed);
    blackbox_ring_[bb_seq & kRingMask] = sample;
    blackbox_seq_.store(bb_seq + 1ULL, std::memory_order_release);

    sent_.fetch_add(1, std::memory_order_relaxed);
    if (!ring_.try_push(sample)) {
      dropped_.fetch_add(1, std::memory_order_release);
      return false;
    }
    return true;
  }

  // Bind the internal black-box ring directly to a signal-safe CrashDumper.
  void bind_blackbox(CrashDumper &dumper, uint64_t tsc_freq_hz = 0,
                     bool chunked = false) const noexcept {
    dumper.bind_ring_buffer(
        reinterpret_cast<const std::byte *>(blackbox_ring_.data()),
        RingCapacity, sizeof(TelemetrySample), &blackbox_seq_, tsc_freq_hz,
        chunked);
  }

  // Signal-safe zero-copy chronological v1 dump of the internal black-box ring.
  [[nodiscard]] std::size_t
  dump_blackbox(CrashDumper &dumper, uint64_t tsc_freq_hz = 0) const noexcept {
    const uint64_t total = blackbox_seq_.load(std::memory_order_acquire);
    return dumper.dump_ring_buffer(
        reinterpret_cast<const std::byte *>(blackbox_ring_.data()),
        RingCapacity, sizeof(TelemetrySample), total, tsc_freq_hz);
  }

  // Signal-safe zero-copy chunked v2 dump of the internal black-box ring.
  [[nodiscard]] std::size_t dump_blackbox_chunked(
      CrashDumper &dumper, uint64_t tsc_freq_hz = 0,
      std::size_t chunk_samples = kDefaultChunkSamples) const noexcept {
    const uint64_t total = blackbox_seq_.load(std::memory_order_acquire);
    return dumper.dump_ring_buffer_chunked(
        reinterpret_cast<const std::byte *>(blackbox_ring_.data()),
        RingCapacity, sizeof(TelemetrySample), total, tsc_freq_hz,
        chunk_samples);
  }

  [[nodiscard]] uint64_t blackbox_written() const noexcept {
    return blackbox_seq_.load(std::memory_order_acquire);
  }

  // Tear-free sample count (reserves 1 guard slot when wrapped).
  [[nodiscard]] std::size_t blackbox_count() const noexcept {
    const uint64_t total = blackbox_seq_.load(std::memory_order_acquire);
    return (total >= RingCapacity) ? (RingCapacity - 1ULL)
                                   : static_cast<std::size_t>(total);
  }

  // Cold-path: drains up to max_samples from SpscRing into ColdArena / Shield.
  // Returns number of samples persisted into Cold/Shield storage.
  std::size_t drain_to_cold(std::size_t max_samples = RingCapacity,
                            uint64_t est_work_ns = 500ULL) noexcept {
    std::size_t drained = 0;
    TelemetrySample s{};
    while (drained < max_samples && ring_.try_pop(s)) {
      const memory::TierBlockMeta meta{memory::TierTag::TelemetryFrame,
                                       s.mission_id, est_work_ns};
      auto res = cold_.allocate(meta, sizeof(TelemetrySample), 64);
      if (res.accepted()) {
        std::memcpy(res.ptr, &s, sizeof(TelemetrySample));
        persisted_.fetch_add(1, std::memory_order_release);
        ++drained;
      } else {
        dropped_.fetch_add(1, std::memory_order_release);
      }
    }
    return drained;
  }

  // Cold-path: seals a byte snapshot into FrozenArena (PAGE_READONLY /
  // PROT_READ) and atomically publishes an immutable const FrozenView*.
  [[nodiscard]] const memory::FrozenView *
  seal_snapshot(std::span<const std::byte> data, uint32_t mission_id,
                memory::FrozenLifetime lifetime =
                    memory::FrozenLifetime::PipelineScoped) noexcept {
    return frozen_.seal_and_publish(data, mission_id,
                                    memory::TierTag::TelemetryFrame, lifetime);
  }

  [[nodiscard]] FrozenType::ReadGuard
  acquire_frozen_view(uint32_t slot_index) noexcept {
    return frozen_.acquire_view(slot_index);
  }

  std::size_t mark_mission_done(uint32_t mission_id) noexcept {
    return frozen_.mark_mission_done(mission_id);
  }

  std::size_t reclaim_frozen() noexcept { return frozen_.reclaim_completed(); }

  std::size_t reclaim_cold_mission(uint32_t mission_id) noexcept {
    return cold_.reclaim_mission(mission_id);
  }

  [[nodiscard]] bool shield_active() const noexcept {
    return cold_.shield_active();
  }
  [[nodiscard]] uint64_t sent_count() const noexcept {
    return sent_.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t persisted_count() const noexcept {
    return persisted_.load(std::memory_order_acquire);
  }
  [[nodiscard]] uint64_t dropped_count() const noexcept {
    return dropped_.load(std::memory_order_acquire);
  }
  [[nodiscard]] const ColdType &cold_arena() const noexcept { return cold_; }
  [[nodiscard]] const FrozenType &frozen_arena() const noexcept {
    return frozen_;
  }
};

} // namespace octulip::ext::flight
