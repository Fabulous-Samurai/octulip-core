#include "octulip/ext/flight_recorder.hpp"
#include "octulip/ext/telemetry_sample.hpp"
#include "memory/tiered_memory.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <thread>

namespace {

using namespace octulip::ext::flight;
using namespace octulip::memory;

} // namespace

// ---------------------------------------------------------------------------
// 1. Property-Based Fuzzing: Randomized PagedBumpArena alloc/reset invariants
// ---------------------------------------------------------------------------
TEST(StressPropertyAndSoak, PropertyBasedArenaInvariants) {
  using TestArena = PagedBumpArena<4096, 8, 50, 64>;
  auto arena = std::make_unique<TestArena>();

  std::mt19937_64 rng(0xC0FFEE123456789ULL);
  std::uniform_int_distribution<std::size_t> size_dist(16, 512);
  std::uniform_int_distribution<int> op_dist(0, 19); // ~5% reset probability

  constexpr int kSteps = 2000;
  std::size_t total_accepted = 0;

  for (int step = 0; step < kSteps; ++step) {
    if (op_dist(rng) == 0) {
      arena->reset_all();
      continue;
    }

    const std::size_t sz = size_dist(rng);
    TierBlockMeta meta{TierTag::TelemetryFrame, static_cast<uint32_t>(step + 1),
                       500};
    auto res = arena->allocate(meta, sz, 64);
    if (res.accepted()) {
      ASSERT_NE(res.ptr, nullptr);
      const auto addr = reinterpret_cast<std::uintptr_t>(res.ptr);
      EXPECT_EQ(addr % 64U, 0U)
          << "Alignment invariant violated at step " << step;
      std::memset(res.ptr, static_cast<int>(step & 0xFF), sz);
      ++total_accepted;
    }
  }

  EXPECT_GT(total_accepted, 0u);
}

// ---------------------------------------------------------------------------
// 2. Property-Based Fuzzing: Randomized bursts on FlightRecorder accounting
// ---------------------------------------------------------------------------
TEST(StressPropertyAndSoak, PropertyBasedRingAccounting) {
  using TestRecorder = FlightRecorder<1024, 4096, 12, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  std::mt19937_64 rng(0xBADC0DECAFEBABEULL);
  std::uniform_int_distribution<std::size_t> burst_dist(1, 256);

  uint64_t seq = 0;
  for (int round = 0; round < 100; ++round) {
    const std::size_t burst = burst_dist(rng);
    for (std::size_t i = 0; i < burst; ++i) {
      TelemetrySample s{};
      s.sequence_id = seq++;
      s.mission_id = static_cast<uint32_t>((round % 8) + 1);
      (void)recorder->record(s);
    }
    (void)recorder->drain_to_cold(burst);
  }

  while (recorder->drain_to_cold(1024) > 0) {
  }

  EXPECT_EQ(recorder->sent_count(), seq);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count());
}

// ---------------------------------------------------------------------------
// 3. Soak / Endurance Test: 200K samples, DWM-friendly yielding consumer
// ---------------------------------------------------------------------------
TEST(StressPropertyAndSoak, SoakEnduranceTelemetry) {
  using TestRecorder = FlightRecorder<2048, 4096, 16, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  constexpr uint64_t kSoakSamples = 200'000ULL;
  std::atomic<bool> done{false};

  std::thread consumer([&]() {
    while (!done.load(std::memory_order_acquire)) {
      (void)recorder->drain_to_cold(1024);
      std::this_thread::yield();
    }
    while (recorder->drain_to_cold(1024) > 0) {
    }
  });

  std::thread producer([&]() {
    for (uint64_t i = 0; i < kSoakSamples; ++i) {
      TelemetrySample s{};
      s.sequence_id = i;
      s.mission_id = static_cast<uint32_t>((i & 7ULL) + 1ULL);
      (void)recorder->record(s);
      if ((i & 0x3FFFULL) == 0x3FFFULL) {
        std::this_thread::yield(); // Keep Windows UI / DWM responsive
      }
    }
    done.store(true, std::memory_order_release);
  });

  producer.join();
  consumer.join();

  EXPECT_EQ(recorder->sent_count(), kSoakSamples);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count());
}
