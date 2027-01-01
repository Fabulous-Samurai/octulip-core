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
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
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

// ---------------------------------------------------------------------------
// 6. Black-box overwrite ring wraps & dumps chronologically with 0 heap allocs
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, BlackBoxRingOverwriteAndDirectCrashDumperDump) {
  constexpr const char *kDumpPath = "octulip_flight_blackbox_test.bin";
  constexpr std::size_t kRingCap = 64;
  constexpr std::size_t kOverflow = 37;
  constexpr std::size_t kTotalSamples = kRingCap + kOverflow;
  constexpr uint64_t kTscFreqHz = 3264000000ULL;

  using TestRecorder = FlightRecorder<kRingCap, 4096, 8, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  for (std::size_t i = 0; i < kTotalSamples; ++i) {
    TelemetrySample s{};
    s.rdtscp = static_cast<uint64_t>((i + 1) * 1000ULL);
    s.sequence_id = static_cast<uint64_t>(i);
    s.mission_id = 42u;
    s.payload[0] = static_cast<uint8_t>(i & 0xFFu);
    (void)recorder->record(s);
  }

  EXPECT_EQ(recorder->blackbox_written(), kTotalSamples);
  EXPECT_EQ(recorder->blackbox_count(), kRingCap - 1u);

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(kDumpPath));
  recorder->bind_blackbox(dumper, kTscFreqHz);

  g_alloc_count.store(0, std::memory_order_relaxed);
  g_track_alloc.store(true, std::memory_order_relaxed);

  const std::size_t written = recorder->dump_blackbox(dumper, kTscFreqHz);

  g_track_alloc.store(false, std::memory_order_relaxed);
  dumper.close();

  constexpr std::size_t kExpectedCount = kRingCap - 1u;
  constexpr std::size_t kPayloadBytes = kExpectedCount * sizeof(TelemetrySample);
  EXPECT_EQ(g_alloc_count.load(std::memory_order_relaxed), 0u)
      << "dump_blackbox() must perform ZERO heap allocations";
  EXPECT_EQ(written, sizeof(FlightDumpHeader) + kPayloadBytes);
  EXPECT_TRUE(dumper.already_dumped());

  FILE *f = std::fopen(kDumpPath, "rb");
  ASSERT_NE(f, nullptr);
  FlightDumpHeader hdr{};
  const std::size_t hread = std::fread(&hdr, 1, sizeof(hdr), f);
  std::array<TelemetrySample, kExpectedCount> read_ring{};
  const std::size_t nread =
      std::fread(read_ring.data(), sizeof(TelemetrySample), kExpectedCount, f);
  std::fclose(f);
  std::remove(kDumpPath);

  ASSERT_EQ(hread, sizeof(FlightDumpHeader));
  EXPECT_EQ(hdr.magic, kFlightDumpMagic);
  EXPECT_EQ(hdr.version, kFlightDumpVersion);
  EXPECT_EQ(hdr.sample_size, sizeof(TelemetrySample));
  EXPECT_EQ(hdr.sample_count, kExpectedCount);
  EXPECT_EQ(hdr.payload_bytes, kPayloadBytes);
  EXPECT_EQ(hdr.tsc_freq_hz, kTscFreqHz);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagRingUnwrapped, 0u);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagFsynced, 0u);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagGuardSlot, 0u);

  ASSERT_EQ(nread, kExpectedCount);
  const auto payload_bytes =
      std::as_bytes(std::span<const TelemetrySample>{read_ring});
  EXPECT_EQ(hdr.checksum_fnv1a64,
            compute_fnv1a64(payload_bytes.data(), payload_bytes.size()));

  for (std::size_t i = 0; i < kExpectedCount; ++i) {
    const uint64_t expected_seq = static_cast<uint64_t>(kOverflow + 1u + i);
    EXPECT_EQ(read_ring[i].sequence_id, expected_seq);
    EXPECT_EQ(read_ring[i].payload[0], static_cast<uint8_t>(expected_seq & 0xFFu));
  }
}

// ---------------------------------------------------------------------------
// 7. Concurrent producer/consumer TSan test with exact accounting conservation
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, ConcurrentProducerConsumerTSanAndExactAccounting) {
  constexpr std::size_t kRingCap = 128;
  constexpr std::size_t kTotalSent = 2000;

  using TestRecorder = FlightRecorder<kRingCap, 4096, 32, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  std::atomic<bool> producer_done{false};
  std::thread consumer([&]() {
    while (!producer_done.load(std::memory_order_acquire)) {
      (void)recorder->drain_to_cold(32);
      std::this_thread::yield();
    }
    // Final drain to account for all remaining queued samples.
    while (recorder->drain_to_cold(kRingCap) > 0) {
    }
  });

  std::thread producer([&]() {
    for (std::size_t i = 0; i < kTotalSent; ++i) {
      TelemetrySample s{};
      s.rdtscp = static_cast<uint64_t>(i + 1);
      s.sequence_id = static_cast<uint64_t>(i);
      s.mission_id = 99u;
      (void)recorder->record(s);
    }
    producer_done.store(true, std::memory_order_release);
  });

  producer.join();
  consumer.join();

  EXPECT_EQ(recorder->sent_count(), kTotalSent);
  EXPECT_EQ(recorder->persisted_count() + recorder->dropped_count(),
            recorder->sent_count());
  EXPECT_EQ(recorder->blackbox_written(), kTotalSent);
  EXPECT_EQ(recorder->blackbox_count(), kRingCap - 1u);
}

// ---------------------------------------------------------------------------
// 8. Chunked v2 black-box dump layout & zero-alloc verification
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, ChunkedBlackBoxDumpAndPartialRecoveryLayout) {
  constexpr const char *kDumpPath = "octulip_flight_chunked_test.bin";
  constexpr std::size_t kRingCap = 128;
  constexpr std::size_t kOverflow = 17;
  constexpr std::size_t kTotalSamples = kRingCap + kOverflow;
  constexpr std::size_t kExpectedCount = kRingCap - 1u;
  constexpr std::size_t kChunkSamples = 32;
  constexpr uint64_t kTscFreqHz = 3264000000ULL;

  using TestRecorder = FlightRecorder<kRingCap, 4096, 8, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();

  for (std::size_t i = 0; i < kTotalSamples; ++i) {
    TelemetrySample s{};
    s.rdtscp = static_cast<uint64_t>((i + 1) * 500ULL);
    s.sequence_id = static_cast<uint64_t>(i);
    s.mission_id = 12u;
    s.payload[0] = static_cast<uint8_t>(i & 0xFFu);
    (void)recorder->record(s);
  }

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(kDumpPath));

  g_alloc_count.store(0, std::memory_order_relaxed);
  g_track_alloc.store(true, std::memory_order_relaxed);

  const std::size_t written =
      recorder->dump_blackbox_chunked(dumper, kTscFreqHz, kChunkSamples);

  g_track_alloc.store(false, std::memory_order_relaxed);
  dumper.close();

  EXPECT_EQ(g_alloc_count.load(std::memory_order_relaxed), 0u)
      << "dump_blackbox_chunked() must perform ZERO heap allocations";
  ASSERT_GT(written, sizeof(FlightDumpHeader));

  FILE *f = std::fopen(kDumpPath, "rb");
  ASSERT_NE(f, nullptr);
  std::vector<std::byte> file_buf(written);
  const std::size_t nread = std::fread(file_buf.data(), 1, written, f);
  std::fclose(f);
  std::remove(kDumpPath);
  ASSERT_EQ(nread, written);

  FlightDumpHeader hdr{};
  std::memcpy(&hdr, file_buf.data(), sizeof(hdr));
  EXPECT_EQ(hdr.magic, kFlightDumpMagic);
  EXPECT_EQ(hdr.version, kFlightDumpVersionChunked);
  EXPECT_EQ(hdr.sample_size, sizeof(TelemetrySample));
  EXPECT_EQ(hdr.sample_count, kExpectedCount);
  EXPECT_EQ(hdr.payload_bytes, written - sizeof(FlightDumpHeader));
  EXPECT_EQ(hdr.tsc_freq_hz, kTscFreqHz);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagRingUnwrapped, 0u);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagGuardSlot, 0u);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagChunked, 0u);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagFsynced, 0u);

  std::size_t off = sizeof(FlightDumpHeader);
  std::vector<TelemetrySample> decoded;
  uint32_t expected_chunk_idx = 0;
  uint64_t running_hash = 14695981039346656037ULL;
  while (off < file_buf.size()) {
    ASSERT_LE(off + sizeof(FlightChunkHeader), file_buf.size());
    FlightChunkHeader chdr{};
    std::memcpy(&chdr, file_buf.data() + off, sizeof(chdr));
    EXPECT_EQ(chdr.magic, kFlightChunkMagic);
    EXPECT_EQ(chdr.chunk_index, expected_chunk_idx++);
    EXPECT_GT(chdr.sample_count, 0u);
    EXPECT_LE(chdr.sample_count, kChunkSamples);
    EXPECT_EQ(chdr.payload_bytes,
              chdr.sample_count * sizeof(TelemetrySample));
    off += sizeof(FlightChunkHeader);
    ASSERT_LE(off + chdr.payload_bytes, file_buf.size());
    const std::byte *cptr = file_buf.data() + off;
    EXPECT_EQ(compute_fnv1a64(cptr, chdr.payload_bytes), chdr.checksum_fnv1a64);
    running_hash = compute_fnv1a64_update(running_hash, cptr, chdr.payload_bytes);
    for (uint32_t j = 0; j < chdr.sample_count; ++j) {
      TelemetrySample s{};
      std::memcpy(&s, cptr + j * sizeof(TelemetrySample), sizeof(s));
      decoded.push_back(s);
    }
    off += chdr.payload_bytes;
  }

  ASSERT_EQ(decoded.size(), kExpectedCount);
  EXPECT_EQ(running_hash, hdr.checksum_fnv1a64);
  for (std::size_t i = 0; i < kExpectedCount; ++i) {
    const uint64_t expected_seq = static_cast<uint64_t>(kOverflow + 1u + i);
    EXPECT_EQ(decoded[i].sequence_id, expected_seq);
  }
}

#if !defined(_WIN32)
// ---------------------------------------------------------------------------
// 9. Real POSIX subprocess crash signal handler test (SIGFPE -> chunked dump)
// ---------------------------------------------------------------------------
TEST(FlightTelemetry, SignalHandlerSubprocessCrashDump) {
  constexpr const char *kDumpPath = "/tmp/octulip_sig_crash_test.bin";
  constexpr uint64_t kTscFreqHz = 3264000000ULL;
  constexpr std::size_t kSamples = 100;
  std::remove(kDumpPath);

  const pid_t pid = ::fork();
  ASSERT_GE(pid, 0);
  if (pid == 0) {
    using TestRecorder = FlightRecorder<256, 4096, 8, 50, 8>;
    static TestRecorder s_rec;
    static CrashDumper s_dumper;
    if (!s_dumper.open_file(kDumpPath)) {
      ::_exit(2);
    }
    s_rec.bind_blackbox(s_dumper, kTscFreqHz, true);
    install_crash_signal_handlers(&s_dumper);
    for (std::size_t i = 0; i < kSamples; ++i) {
      TelemetrySample s{};
      s.rdtscp = static_cast<uint64_t>((i + 1) * 1000ULL);
      s.sequence_id = static_cast<uint64_t>(i);
      s.mission_id = 77u;
      s.payload[0] = static_cast<uint8_t>(i);
      (void)s_rec.record(s);
    }
    ::raise(SIGFPE);
    ::_exit(3);
  }

  int status = 0;
  ASSERT_EQ(::waitpid(pid, &status, 0), pid);
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGFPE);

  FILE *f = std::fopen(kDumpPath, "rb");
  ASSERT_NE(f, nullptr);
  std::fseek(f, 0, SEEK_END);
  const long fsize = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  ASSERT_GT(fsize, static_cast<long>(sizeof(FlightDumpHeader)));
  std::vector<std::byte> buf(static_cast<std::size_t>(fsize));
  const std::size_t nread = std::fread(buf.data(), 1, buf.size(), f);
  std::fclose(f);
  std::remove(kDumpPath);
  ASSERT_EQ(nread, buf.size());

  FlightDumpHeader hdr{};
  std::memcpy(&hdr, buf.data(), sizeof(hdr));
  EXPECT_EQ(hdr.magic, kFlightDumpMagic);
  EXPECT_EQ(hdr.version, kFlightDumpVersionChunked);
  EXPECT_EQ(hdr.sample_count, kSamples);
  EXPECT_EQ(hdr.tsc_freq_hz, kTscFreqHz);
  EXPECT_NE(hdr.dump_flags & kFlightDumpFlagChunked, 0u);

  std::size_t off = sizeof(FlightDumpHeader);
  std::size_t seen = 0;
  uint64_t hash = 14695981039346656037ULL;
  while (off < buf.size()) {
    ASSERT_LE(off + sizeof(FlightChunkHeader), buf.size());
    FlightChunkHeader chdr{};
    std::memcpy(&chdr, buf.data() + off, sizeof(chdr));
    EXPECT_EQ(chdr.magic, kFlightChunkMagic);
    off += sizeof(FlightChunkHeader);
    ASSERT_LE(off + chdr.payload_bytes, buf.size());
    const std::byte *cptr = buf.data() + off;
    EXPECT_EQ(compute_fnv1a64(cptr, chdr.payload_bytes), chdr.checksum_fnv1a64);
    hash = compute_fnv1a64_update(hash, cptr, chdr.payload_bytes);
    for (uint32_t j = 0; j < chdr.sample_count; ++j) {
      TelemetrySample s{};
      std::memcpy(&s, cptr + j * sizeof(TelemetrySample), sizeof(s));
      EXPECT_EQ(s.sequence_id, static_cast<uint64_t>(seen));
      ++seen;
    }
    off += chdr.payload_bytes;
  }
  EXPECT_EQ(seen, kSamples);
  EXPECT_EQ(hash, hdr.checksum_fnv1a64);
}
#endif
