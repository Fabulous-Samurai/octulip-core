#include "octulip/ext/flight_recorder.hpp"
#include "octulip/ext/telemetry_sample.hpp"
#include "memory/tiered_memory.hpp"
#include "telemetry/octulip_telemetry_abi.h"
#include "telemetry/seqlock.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using namespace octulip::ext::flight;
using namespace octulip::memory;

std::atomic<uint64_t> g_reg_alloc_count{0};
std::atomic<bool> g_reg_track_alloc{false};

} // namespace

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) &&         \
    !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
void *operator new(std::size_t size) {
  if (g_reg_track_alloc.load(std::memory_order_relaxed)) {
    g_reg_alloc_count.fetch_add(1, std::memory_order_relaxed);
  }
  if (void *p = std::malloc(size == 0 ? 1 : size))
    return p;
  throw std::bad_alloc{};
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
#endif

// ---------------------------------------------------------------------------
// 1. TelemetryAbiLayoutTest — Compile-time C-ABI contract verification
// ---------------------------------------------------------------------------
TEST(OctulipRegression, TelemetryAbiLayoutTest) {
  static_assert(std::is_standard_layout_v<OctulipTelemetrySnapshot>,
                "OctulipTelemetrySnapshot must be standard-layout");
  static_assert(std::is_trivially_copyable_v<OctulipTelemetrySnapshot>,
                "OctulipTelemetrySnapshot must be trivially copyable");
  static_assert(sizeof(OctulipTelemetrySnapshot) == 56,
                "OctulipTelemetrySnapshot size must match C-ABI contract (56B)");
  static_assert(alignof(OctulipTelemetrySnapshot) == 8,
                "OctulipTelemetrySnapshot alignment must be 8 bytes");

  OctulipTelemetrySnapshot snap{};
  snap.epoch_id = 1;
  snap.orders_processed = 100000;
  snap.petal_slab_utilization_pct = 99.61;
  snap.buffer_shield_hwm_pct = 12.5;
  snap.lob_throughput_m_ord_s = 5.44;
  snap.latency_p99_9_ns = 626.2;
  snap.lob_mode = 0;
  snap.shield_active = 0;

  OctulipTelemetrySnapshot copy{};
  std::memcpy(&copy, &snap, sizeof(snap));
  EXPECT_EQ(copy.orders_processed, 100000u);
  EXPECT_DOUBLE_EQ(copy.petal_slab_utilization_pct, 99.61);
}

// ---------------------------------------------------------------------------
// 2. ZeroHeapHotPathTest — 100K iterations strictly 0 heap allocations
// ---------------------------------------------------------------------------
TEST(OctulipRegression, ZeroHeapHotPathTest) {
  using TestRecorder = FlightRecorder<4096, 4096, 16, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  constexpr uint64_t kIterations = 100'000ULL;

  g_reg_alloc_count.store(0, std::memory_order_relaxed);
  g_reg_track_alloc.store(true, std::memory_order_relaxed);

  for (uint64_t i = 0; i < kIterations; ++i) {
    TelemetrySample s{};
    s.sequence_id = i;
    s.mission_id = 1;
    (void)recorder->record(s);
    if ((i & 0x3FFULL) == 0x3FFULL) {
      // Periodically drain on cold path so ring stays non-blocking
      (void)recorder->drain_to_cold(1024);
    }
  }

  g_reg_track_alloc.store(false, std::memory_order_relaxed);

  EXPECT_EQ(g_reg_alloc_count.load(std::memory_order_relaxed), 0u)
      << "100K hot-path iterations must perform strictly ZERO heap allocations";
  EXPECT_EQ(recorder->sent_count(), kIterations);
}

// ---------------------------------------------------------------------------
// 3. BumpArenaResetStressTest — 64B alignment & bounds across reset cycles
// ---------------------------------------------------------------------------
TEST(OctulipRegression, BumpArenaResetStressTest) {
  using TestArena = PagedBumpArena<4096, 8, 50, 64>;
  auto arena = std::make_unique<TestArena>();

  constexpr int kResetCycles = 25;
  constexpr std::size_t kAllocSize = 128;

  for (int cycle = 0; cycle < kResetCycles; ++cycle) {
    std::size_t accepted = 0;
    TierBlockMeta meta{TierTag::TelemetryFrame, static_cast<uint32_t>(cycle + 1), 500};

    while (true) {
      auto res = arena->allocate(meta, kAllocSize, 64);
      if (!res.accepted()) {
        break;
      }
      ASSERT_NE(res.ptr, nullptr);
      const auto addr = reinterpret_cast<std::uintptr_t>(res.ptr);
      EXPECT_EQ(addr % 64U, 0U)
          << "Allocation must stay 64B aligned on cycle " << cycle;
      std::memset(res.ptr, static_cast<int>(cycle & 0xFF), kAllocSize);
      ++accepted;
    }

    EXPECT_GT(accepted, 0u);
    arena->reset_all();
  }
}

// ---------------------------------------------------------------------------
// 4. TelemetryBackpressureTest — High-speed SPSC stress & exact accounting
// ---------------------------------------------------------------------------
TEST(OctulipRegression, TelemetryBackpressureTest) {
  using TestRecorder = FlightRecorder<1024, 4096, 8, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  constexpr uint64_t kTotalSent = 50'000ULL;
  std::atomic<bool> producer_done{false};

  std::thread consumer([&]() {
    while (!producer_done.load(std::memory_order_acquire)) {
      (void)recorder->drain_to_cold(512);
      std::this_thread::yield();
    }
    // Final drain to guarantee every queued item is accounted for
    while (recorder->drain_to_cold(1024) > 0) {
    }
  });

  std::thread producer([&]() {
    for (uint64_t i = 0; i < kTotalSent; ++i) {
      TelemetrySample s{};
      s.sequence_id = i;
      s.mission_id = 42;
      (void)recorder->record(s);
    }
    producer_done.store(true, std::memory_order_release);
  });

  producer.join();
  consumer.join();

  EXPECT_EQ(recorder->sent_count(), kTotalSent);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count())
      << "Exact backpressure accounting violated: persisted + dropped != sent";
}

// ---------------------------------------------------------------------------
// 5. SeqlockTornReadStressTest — 1W + 4R, 200K updates, 0 torn reads
// ---------------------------------------------------------------------------
TEST(OctulipRegression, SeqlockTornReadStressTest) {
  octulip::telemetry::Seqlock<OctulipTelemetrySnapshot> lock;

  constexpr uint64_t kUpdates = 200'000ULL;
  std::atomic<bool> done{false};
  std::atomic<int> ready{0};
  std::atomic<uint64_t> torn_reads{0};
  std::atomic<uint64_t> total_reads{0};

  auto reader_fn = [&]() {
    ready.fetch_add(1, std::memory_order_release);
    OctulipTelemetrySnapshot s{};
    uint64_t local_reads = 0;
    while (!done.load(std::memory_order_acquire)) {
      if (lock.try_read(s)) {
        const uint64_t expected_orders = s.epoch_id * 100ULL;
        const uint32_t expected_mode = static_cast<uint32_t>(s.epoch_id & 1ULL);
        if (s.orders_processed != expected_orders ||
            s.lob_mode != expected_mode) {
          torn_reads.fetch_add(1, std::memory_order_relaxed);
        }
        ++local_reads;
      }
    }
    total_reads.fetch_add(local_reads, std::memory_order_relaxed);
  };

  std::vector<std::thread> readers;
  readers.reserve(4);
  for (int i = 0; i < 4; ++i) {
    readers.emplace_back(reader_fn);
  }
  while (ready.load(std::memory_order_acquire) < 4) {
    std::this_thread::yield();
  }

  for (uint64_t epoch = 1; epoch <= kUpdates; ++epoch) {
    OctulipTelemetrySnapshot snap{};
    snap.epoch_id = epoch;
    snap.orders_processed = epoch * 100ULL;
    snap.petal_slab_utilization_pct = 99.61;
    snap.buffer_shield_hwm_pct = static_cast<double>(epoch % 100ULL);
    snap.lob_throughput_m_ord_s = 5.44;
    snap.latency_p99_9_ns = 626.2;
    snap.lob_mode = static_cast<uint32_t>(epoch & 1ULL);
    snap.shield_active = (snap.buffer_shield_hwm_pct >= 85.0) ? 1U : 0U;
    lock.publish(snap);
  }
  done.store(true, std::memory_order_release);

  for (auto &t : readers) {
    t.join();
  }

  EXPECT_EQ(torn_reads.load(std::memory_order_relaxed), 0u)
      << "Seqlock must never produce a torn or inconsistent snapshot";
  EXPECT_GT(total_reads.load(std::memory_order_relaxed), 0u);
}
