#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/flight_recorder.hpp"
#include "octulip/ext/telemetry_sample.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <span>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

using namespace octulip::ext::flight;
using namespace octulip::memory;

std::atomic<uint64_t> g_alloc_count{0};
std::atomic<bool> g_track_alloc{false};

} // namespace

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
void *operator new(std::size_t size) {
  if (g_track_alloc.load(std::memory_order_relaxed)) {
    g_alloc_count.fetch_add(1, std::memory_order_relaxed);
  }
  if (void *p = std::malloc(size == 0 ? 1 : size))
    return p;
  throw std::bad_alloc{};
}

void operator delete(void *p) noexcept { std::free(p); }

void operator delete(void *p, std::size_t) noexcept { std::free(p); }
#endif

// ---------------------------------------------------------------------------
// 1. TelemetrySample 64B POD static_assert verification
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, SampleLayoutAndPodContract) {
  static_assert(alignof(TelemetrySample) == 64);
  static_assert(sizeof(TelemetrySample) == 64);
  static_assert(std::is_standard_layout_v<TelemetrySample>);
  static_assert(std::is_trivially_copyable_v<TelemetrySample>);

  TelemetrySample s{};
  s.rdtscp = 123456ULL;
  s.sequence_id = 42ULL;
  s.epoch_id = 7U;
  s.mission_id = 9U;
  s.channel_id = 3U;
  s.flags = static_cast<uint16_t>(SampleFlags::EpochStart);
  s.payload[0] = 0xAB;

  EXPECT_EQ(s.sequence_id, 42ULL);
  EXPECT_EQ(s.payload[0], 0xAB);
}

// ---------------------------------------------------------------------------
// 2. Zero heap allocations on hot-path record()
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, HotPathRecordZeroHeapAlloc) {
  using TestRecorder = FlightRecorder<1024, 4096, 12, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  g_alloc_count.store(0, std::memory_order_relaxed);
  g_track_alloc.store(true, std::memory_order_relaxed);

  for (uint64_t i = 0; i < 512; ++i) {
    TelemetrySample s{};
    s.sequence_id = i;
    s.mission_id = 1;
    EXPECT_TRUE(recorder->record(s));
  }

  g_track_alloc.store(false, std::memory_order_relaxed);

  EXPECT_EQ(g_alloc_count.load(std::memory_order_relaxed), 0u)
      << "Hot-path record() must perform ZERO heap allocations";
  EXPECT_EQ(recorder->sent_count(), 512u);
  EXPECT_EQ(recorder->dropped_count(), 0u);
  EXPECT_EQ(recorder->drain_to_cold(512), 512u);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count());
}

// ---------------------------------------------------------------------------
// 3. Burst overflow -> %85 BufferShieldArena + exact loss accounting
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, BurstActivatesShieldAndExactAccounting) {
  // Small ring (256 slots), ColdArena: 4 x 1024B = 4 KB (64 samples), Shield:
  // 50% = 2 KB (32 samples)
  using TestRecorder = FlightRecorder<256, 1024, 4, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  constexpr std::size_t kTotalBurst = 160; // > 64 main + 32 shield
  for (std::size_t i = 0; i < kTotalBurst; ++i) {
    TelemetrySample s{};
    s.sequence_id = static_cast<uint64_t>(i);
    s.mission_id = 77;
    (void)recorder->record(s);
  }

  const std::size_t persisted = recorder->drain_to_cold(kTotalBurst);
  EXPECT_GT(persisted, 0u);
  EXPECT_TRUE(recorder->shield_active());
  EXPECT_GT(recorder->dropped_count(), 0u);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count());
}

// ---------------------------------------------------------------------------
// 4. FrozenArena PAGE_READONLY post-flight view
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, FrozenSnapshotIsReadOnlyAndReadable) {
  using TestRecorder = FlightRecorder<256, 1024, 4, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  std::array<TelemetrySample, 4> samples{};
  for (uint32_t i = 0; i < 4; ++i) {
    samples[i].sequence_id = 1000 + i;
    samples[i].mission_id = 55;
    samples[i].payload[0] = static_cast<uint8_t>(0x10 + i);
  }

  const auto bytes = std::as_bytes(std::span<const TelemetrySample>{samples});
  const FrozenView *view =
      recorder->seal_snapshot(bytes, 55, FrozenLifetime::PipelineScoped);
  ASSERT_NE(view, nullptr);
  EXPECT_TRUE(view->read_only_locked);

#if defined(_WIN32)
  MEMORY_BASIC_INFORMATION mbi{};
  ASSERT_NE(VirtualQuery(view->data, &mbi, sizeof(mbi)), 0u);
  EXPECT_EQ(mbi.Protect, static_cast<DWORD>(PAGE_READONLY));
#endif

  auto guard = recorder->acquire_frozen_view(view->slot_index);
  ASSERT_TRUE(static_cast<bool>(guard));
  auto read_back = guard.view()->as_span<TelemetrySample>();
  ASSERT_EQ(read_back.size(), 4u);
  EXPECT_EQ(read_back[2].sequence_id, 1002u);
  EXPECT_EQ(read_back[2].payload[0], 0x12u);

  guard.release();
  EXPECT_EQ(recorder->mark_mission_done(55), 1u);
  EXPECT_EQ(recorder->reclaim_frozen(), 1u);
}

// ---------------------------------------------------------------------------
// 5. Simulated CrashDumper write & read-back verification (signal-safe)
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, CrashDumperWritesAndReadsBackTailBytes) {
  constexpr const char *kDumpPath = "octulip_flight_crash_test.bin";

  std::array<TelemetrySample, 8> samples{};
  for (uint32_t i = 0; i < 8; ++i) {
    samples[i].sequence_id = 500 + i;
    samples[i].mission_id = 88;
    samples[i].payload[0] = static_cast<uint8_t>(0xA0 + i);
  }

  const auto all_bytes =
      std::as_bytes(std::span<const TelemetrySample>{samples});

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(kDumpPath));
  dumper.bind_buffer(all_bytes);

  g_alloc_count.store(0, std::memory_order_relaxed);
  g_track_alloc.store(true, std::memory_order_relaxed);

  // Dump last 4 samples (256 bytes)
  constexpr std::size_t kTailBytes = 4 * sizeof(TelemetrySample);
  const std::size_t written = dumper.dump_last_bytes(kTailBytes);

  g_track_alloc.store(false, std::memory_order_relaxed);
  dumper.close();

  EXPECT_EQ(g_alloc_count.load(std::memory_order_relaxed), 0u)
      << "CrashDumper dump_last_bytes() must be allocation-free";
  EXPECT_EQ(written, sizeof(FlightDumpHeader) + kTailBytes);
  EXPECT_TRUE(dumper.already_dumped());

  // Read back and verify 64B header + checksum + exact tail content
  FILE *f = std::fopen(kDumpPath, "rb");
  ASSERT_NE(f, nullptr);
  FlightDumpHeader hdr{};
  const std::size_t hread = std::fread(&hdr, 1, sizeof(hdr), f);
  std::array<TelemetrySample, 4> read_tail{};
  const std::size_t nread =
      std::fread(read_tail.data(), sizeof(TelemetrySample), 4, f);
  std::fclose(f);
  std::remove(kDumpPath);

  ASSERT_EQ(hread, sizeof(FlightDumpHeader));
  EXPECT_EQ(hdr.magic, kFlightDumpMagic);
  EXPECT_EQ(hdr.version, kFlightDumpVersion);
  EXPECT_EQ(hdr.sample_size, sizeof(TelemetrySample));
  EXPECT_EQ(hdr.sample_count, 4u);
  EXPECT_EQ(hdr.payload_bytes, kTailBytes);

  ASSERT_EQ(nread, 4u);
  const auto tail_bytes =
      std::as_bytes(std::span<const TelemetrySample>{read_tail});
  EXPECT_EQ(hdr.checksum_fnv1a64,
            compute_fnv1a64(tail_bytes.data(), tail_bytes.size()));
  EXPECT_EQ(read_tail[0].sequence_id, 504u);
  EXPECT_EQ(read_tail[3].sequence_id, 507u);
  EXPECT_EQ(read_tail[3].payload[0], 0xA7u);
}
