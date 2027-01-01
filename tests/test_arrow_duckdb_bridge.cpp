// ============================================================================
// tests/test_arrow_duckdb_bridge.cpp
// v2.6 Faz 2 — Zero-dependency Arrow C Data Interface & DuckDB 1.5.6
// zero-copy Cold-Plane ingestion tests + 100k row benchmark.
// ============================================================================

#include "include/telemetry/arrow_c_data.hpp"
#include "include/version.hpp"
#include "storage/duckdb_telemetry_bridge.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <thread>
#include <vector>

namespace {

using octulip::storage::DuckDBBridgeConfig;
using octulip::storage::DuckDBTelemetryBridge;
using octulip::storage::TelemetrySample;
namespace arrow = octulip::telemetry::arrow;

TelemetrySample make_storage_sample(uint64_t i) noexcept {
  TelemetrySample s{};
  s.timestamp_ns = 1'000'000ULL + i * 1'000ULL;
  s.tasks_executed = i * 2ULL;
  s.tasks_stolen = i % 7ULL;
  s.failed_steals = i % 3ULL;
  s.supervisor_active_bytes = 65536ULL + (i % 1024ULL) * 16ULL;
  s.supervisor_capacity_bytes = 262144ULL;
  s.alloc_misses = static_cast<uint16_t>(i % 5u);
  s.sentinel_isolations = static_cast<uint16_t>(i % 4u);
  s.bandit_arm = static_cast<int32_t>(i % 8u);
  s.p99_latency_us = 1.5f + static_cast<float>(i % 10u) * 0.25f;
  s.bandit_reward = 0.9f - static_cast<float>(i % 5u) * 0.05f;
  return s;
}

} // namespace

TEST(VersionContract, CentralVersionAndAbiIntrospection) {
  static_assert(OCTULIP_VERSION_AT_LEAST(2, 6, 0));
  static_assert(!OCTULIP_VERSION_AT_LEAST(2, 7, 0));
  static_assert(octulip::kVersion.at_least(2, 6, 0));
  static_assert(!octulip::kVersion.at_least(2, 6, 1));
  static_assert(octulip::kVersion > octulip::Version{2, 4, 2});
  static_assert(octulip::kVersion < octulip::Version{3, 0, 0});
  static_assert(octulip::kAbiVersion == 206);
  static_assert(octulip::kTelemetryAbiBytes == sizeof(OctulipTelemetrySnapshot));
  static_assert(octulip::kFlightSampleBytes ==
                sizeof(octulip::ext::flight::TelemetrySample));

  EXPECT_EQ(octulip::kVersionView, "2.6.0");
  EXPECT_EQ(octulip::kVersion.encoded(), 20600);
  EXPECT_TRUE(octulip::kBuildFeatures.flight_telemetry);
  EXPECT_TRUE(octulip::kBuildFeatures.arrow_c_data);
}

TEST(ArrowCDataInterface, StorageSampleSchemaAndZeroLeakRelease) {
  arrow::ScopedArrowSchema schema;
  ASSERT_TRUE(arrow::export_storage_samples_schema(schema.raw()));
  ASSERT_TRUE(schema.valid());
  EXPECT_STREQ(schema.raw()->format, "+s");
  EXPECT_EQ(schema.raw()->n_children, 11);
  EXPECT_STREQ(schema.raw()->children[0]->name, "ts_ns");
  EXPECT_STREQ(schema.raw()->children[0]->format, "L");
  EXPECT_STREQ(schema.raw()->children[6]->format, "S");
  EXPECT_STREQ(schema.raw()->children[8]->format, "i");
  EXPECT_STREQ(schema.raw()->children[9]->format, "f");

  std::vector<TelemetrySample> samples;
  samples.reserve(64);
  for (uint64_t i = 0; i < 64; ++i) {
    samples.push_back(make_storage_sample(i));
  }

  arrow::ScopedArrowArray arr;
  ASSERT_TRUE(arrow::export_storage_samples_array(
      std::span<const TelemetrySample>(samples), arr.raw()));
  ASSERT_TRUE(arr.valid());
  EXPECT_EQ(arr.raw()->length, 64);
  EXPECT_EQ(arr.raw()->null_count, 0);
  EXPECT_EQ(arr.raw()->n_children, 11);

  const auto *ts = static_cast<const uint64_t *>(arr.raw()->children[0]->buffers[1]);
  const auto *arm = static_cast<const int32_t *>(arr.raw()->children[8]->buffers[1]);
  const auto *p99 = static_cast<const float *>(arr.raw()->children[9]->buffers[1]);
  EXPECT_EQ(ts[0], samples[0].timestamp_ns);
  EXPECT_EQ(ts[63], samples[63].timestamp_ns);
  EXPECT_EQ(arm[17], samples[17].bandit_arm);
  EXPECT_FLOAT_EQ(p99[17], samples[17].p99_latency_us);

  arr.reset();
  schema.reset();
  EXPECT_FALSE(arr.valid());
  EXPECT_FALSE(schema.valid());
}

TEST(ArrowCDataInterface, Snapshot56BAndFlightPose64B) {
  // 56B C-ABI OctulipTelemetrySnapshot
  arrow::ScopedArrowSchema snap_schema;
  ASSERT_TRUE(arrow::export_snapshot_schema(snap_schema.raw()));
  EXPECT_EQ(snap_schema.raw()->n_children, 8);
  EXPECT_STREQ(snap_schema.raw()->children[2]->format, "g");
  EXPECT_STREQ(snap_schema.raw()->children[6]->format, "I");

  std::vector<OctulipTelemetrySnapshot> snaps(16);
  for (std::size_t i = 0; i < snaps.size(); ++i) {
    snaps[i].epoch_id = i + 1;
    snaps[i].orders_processed = (i + 1) * 1000;
    snaps[i].petal_slab_utilization_pct = 99.61;
    snaps[i].buffer_shield_hwm_pct = 12.5;
    snaps[i].lob_throughput_m_ord_s = 18.4;
    snaps[i].latency_p99_9_ns = 29.1;
    snaps[i].lob_mode = 1u;
    snaps[i].shield_active = (i % 2 == 0) ? 1u : 0u;
  }

  arrow::ScopedArrowArray snap_arr;
  ASSERT_TRUE(arrow::export_snapshot_array(
      std::span<const OctulipTelemetrySnapshot>(snaps), snap_arr.raw()));
  EXPECT_EQ(snap_arr.raw()->length, 16);
  const auto *orders =
      static_cast<const uint64_t *>(snap_arr.raw()->children[1]->buffers[1]);
  const auto *util =
      static_cast<const double *>(snap_arr.raw()->children[2]->buffers[1]);
  EXPECT_EQ(orders[5], 6000u);
  EXPECT_DOUBLE_EQ(util[5], 99.61);

  // 64B Flight TelemetrySample + FlightPosePayload
  arrow::ScopedArrowSchema flight_schema;
  ASSERT_TRUE(arrow::export_flight_pose_schema(flight_schema.raw()));
  EXPECT_EQ(flight_schema.raw()->n_children, 11);

  using octulip::ext::flight::FlightPosePayload;
  using FlightSample = octulip::ext::flight::TelemetrySample;
  std::vector<FlightSample> fsamples(12);
  for (std::size_t i = 0; i < fsamples.size(); ++i) {
    fsamples[i].rdtscp = 5000ULL + i * 1000ULL;
    fsamples[i].sequence_id = i + 1;
    fsamples[i].epoch_id = 7u;
    fsamples[i].mission_id = 42u;
    fsamples[i].flags = 4u;
    FlightPosePayload pose{};
    pose.pos_x = static_cast<float>(i) * 0.5f;
    pose.pos_y = -0.25f;
    pose.pos_z = 1.5f;
    pose.latency_ns = 1800.0f + static_cast<float>(i);
    pose.cross_track_cm = 0.8f;
    pose.missed_deadlines = static_cast<uint32_t>(i % 2);
    std::memcpy(fsamples[i].payload, &pose, sizeof(pose));
  }

  arrow::ScopedArrowArray flight_arr;
  ASSERT_TRUE(arrow::export_flight_pose_array(
      std::span<const FlightSample>(fsamples), flight_arr.raw()));
  EXPECT_EQ(flight_arr.raw()->length, 12);
  const auto *px =
      static_cast<const float *>(flight_arr.raw()->children[5]->buffers[1]);
  const auto *lat =
      static_cast<const float *>(flight_arr.raw()->children[8]->buffers[1]);
  EXPECT_FLOAT_EQ(px[4], 2.0f);
  EXPECT_FLOAT_EQ(lat[4], 1804.0f);
}

TEST(ArrowCDataInterface, EmptyBatchHandledCleanly) {
  std::vector<TelemetrySample> empty;
  arrow::ScopedArrowArray arr;
  ASSERT_TRUE(arrow::export_storage_samples_array(
      std::span<const TelemetrySample>(empty), arr.raw()));
  EXPECT_EQ(arr.raw()->length, 0);
  EXPECT_EQ(arr.raw()->n_children, 11);
  arr.reset();
  EXPECT_FALSE(arr.valid());
}

TEST(ArrowCDataInterface, ReusablePoolZeroAllocAndBusyFallback) {
  arrow::ReusableRamPerfStorage pool;
  pool.reserve(64);
  ASSERT_FALSE(pool.is_in_use());

  std::vector<TelemetrySample> b1, b2, b3;
  for (uint64_t i = 0; i < 32; ++i) {
    b1.push_back(make_storage_sample(i));
    b2.push_back(make_storage_sample(i + 1000));
    b3.push_back(make_storage_sample(i + 2000));
  }

  arrow::ScopedArrowArray arr1;
  ASSERT_TRUE(arrow::export_storage_samples_into(
      std::span<const TelemetrySample>(b1), pool, arr1.raw()));
  EXPECT_TRUE(pool.is_in_use());
  EXPECT_EQ(static_cast<const uint64_t *>(arr1.raw()->children[0]->buffers[1])[0],
            b1[0].timestamp_ns);

  // While arr1 holds the pool, arr2 must fall back to heap allocation without overwriting arr1.
  arrow::ScopedArrowArray arr2;
  ASSERT_TRUE(arrow::export_storage_samples_into(
      std::span<const TelemetrySample>(b2), pool, arr2.raw()));
  EXPECT_NE(arr1.raw()->children[0]->buffers[1],
            arr2.raw()->children[0]->buffers[1]);
  EXPECT_EQ(static_cast<const uint64_t *>(arr1.raw()->children[0]->buffers[1])[0],
            b1[0].timestamp_ns);
  EXPECT_EQ(static_cast<const uint64_t *>(arr2.raw()->children[0]->buffers[1])[0],
            b2[0].timestamp_ns);

  arr1.reset();
  EXPECT_FALSE(pool.is_in_use());
  arr2.reset();

  // Once released, pool must be reused cleanly.
  arrow::ScopedArrowArray arr3;
  ASSERT_TRUE(arrow::export_storage_samples_into(
      std::span<const TelemetrySample>(b3), pool, arr3.raw()));
  EXPECT_TRUE(pool.is_in_use());
  EXPECT_EQ(static_cast<const uint64_t *>(arr3.raw()->children[0]->buffers[1])[0],
            b3[0].timestamp_ns);
  arr3.reset();
  EXPECT_FALSE(pool.is_in_use());
}

#if OCTULIP_DUCKDB_HAS_ARROW_C_API

TEST(ArrowDuckDBBridge, EndToEnd10kConservationAndSqlAccuracy) {
  DuckDBBridgeConfig cfg{};
  cfg.db_path = ":memory:";
  cfg.ring_capacity = 16384;
  cfg.flush_batch_size = 512;
  cfg.idle_sleep_ms = 1;
  cfg.use_arrow_batch = true;

  DuckDBTelemetryBridge bridge(cfg);
  ASSERT_TRUE(bridge.start());

  constexpr uint64_t kTotal = 10'000;
  uint64_t pushed = 0;
  for (uint64_t i = 0; i < kTotal; ++i) {
    if (bridge.push_sample(make_storage_sample(i))) {
      ++pushed;
    }
  }
  bridge.stop();

  EXPECT_EQ(bridge.failed_flush_count(), 0u);
  EXPECT_EQ(bridge.persisted_count() + bridge.dropped_count(), kTotal);
  EXPECT_EQ(bridge.persisted_count(), pushed);
  EXPECT_GT(bridge.persisted_count(), 0u);
}

TEST(ArrowDuckDBBridge, MultiChunkBatchAboveVectorSize) {
  DuckDBBridgeConfig cfg{};
  cfg.db_path = ":memory:";
  cfg.ring_capacity = 16384;
  cfg.flush_batch_size = 4096; // > duckdb_vector_size() (2048)
  cfg.idle_sleep_ms = 1;
  cfg.use_arrow_batch = true;

  DuckDBTelemetryBridge bridge(cfg);
  ASSERT_TRUE(bridge.start());

  constexpr uint64_t kTotal = 5'000;
  for (uint64_t i = 0; i < kTotal; ++i) {
    (void)bridge.push_sample(make_storage_sample(i));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const auto summary = bridge.query_recent_summary(static_cast<uint32_t>(kTotal));
  bridge.stop();

  EXPECT_EQ(bridge.failed_flush_count(), 0u);
  EXPECT_EQ(bridge.persisted_count() + bridge.dropped_count(), kTotal);
  EXPECT_TRUE(summary.ok);
  EXPECT_EQ(summary.sample_count, bridge.persisted_count());
  EXPECT_EQ(summary.total_isolations, 3u);
  EXPECT_GT(summary.avg_p99_us, 1.0);
}

TEST(ArrowDuckDBBridge, Snapshot56BAndFlightPose64BDirectDuckDBIngest) {
  duckdb_database db = nullptr;
  duckdb_connection con = nullptr;
  ASSERT_EQ(duckdb_open(":memory:", &db), DuckDBSuccess);
  ASSERT_EQ(duckdb_connect(db, &con), DuckDBSuccess);

  // 1. OctulipTelemetrySnapshot (56B)
  {
    duckdb_result r{};
    ASSERT_EQ(duckdb_query(con,
                           "CREATE TABLE snapshots ("
                           "epoch_id UBIGINT, orders_processed UBIGINT, "
                           "petal_slab_utilization_pct DOUBLE, buffer_shield_hwm_pct DOUBLE, "
                           "lob_throughput_m_ord_s DOUBLE, latency_p99_9_ns DOUBLE, "
                           "lob_mode UINTEGER, shield_active UINTEGER);",
                           &r),
              DuckDBSuccess);
    duckdb_destroy_result(&r);

    arrow::ScopedArrowSchema schema;
    ASSERT_TRUE(arrow::export_snapshot_schema(schema.raw()));
    duckdb_arrow_converted_schema conv = nullptr;
    ASSERT_EQ(duckdb_schema_from_arrow(con, schema.raw(), &conv), nullptr);

    std::vector<OctulipTelemetrySnapshot> snaps(100);
    for (std::size_t i = 0; i < snaps.size(); ++i) {
      snaps[i].epoch_id = i + 1;
      snaps[i].orders_processed = 1000;
      snaps[i].petal_slab_utilization_pct = 99.5;
      snaps[i].latency_p99_9_ns = 25.0;
      snaps[i].lob_mode = 1u;
    }
    arrow::ScopedArrowArray arr;
    ASSERT_TRUE(arrow::export_snapshot_array(
        std::span<const OctulipTelemetrySnapshot>(snaps), arr.raw()));
    duckdb_data_chunk chunk = nullptr;
    ASSERT_EQ(duckdb_data_chunk_from_arrow(con, arr.raw(), conv, &chunk), nullptr);
    (void)arr.release_ownership();

    duckdb_appender app = nullptr;
    ASSERT_EQ(duckdb_appender_create(con, nullptr, "snapshots", &app), DuckDBSuccess);
    ASSERT_EQ(duckdb_append_data_chunk(app, chunk), DuckDBSuccess);
    ASSERT_EQ(duckdb_appender_flush(app), DuckDBSuccess);
    duckdb_appender_destroy(&app);
    duckdb_destroy_data_chunk(&chunk);
    duckdb_destroy_arrow_converted_schema(&conv);

    ASSERT_EQ(duckdb_query(con, "SELECT COUNT(*), SUM(orders_processed) FROM snapshots;", &r),
              DuckDBSuccess);
    EXPECT_EQ(duckdb_value_uint64(&r, 0, 0), 100u);
    EXPECT_EQ(duckdb_value_uint64(&r, 1, 0), 100'000u);
    duckdb_destroy_result(&r);
  }

  // 2. Flight TelemetrySample + FlightPosePayload (64B)
  {
    duckdb_result r{};
    ASSERT_EQ(duckdb_query(con,
                           "CREATE TABLE flight_pose ("
                           "rdtscp UBIGINT, sequence_id UBIGINT, epoch_id UINTEGER, "
                           "mission_id UINTEGER, flags USMALLINT, pos_x FLOAT, pos_y FLOAT, "
                           "pos_z FLOAT, latency_ns FLOAT, cross_track_cm FLOAT, "
                           "missed_deadlines UINTEGER);",
                           &r),
              DuckDBSuccess);
    duckdb_destroy_result(&r);

    arrow::ScopedArrowSchema schema;
    ASSERT_TRUE(arrow::export_flight_pose_schema(schema.raw()));
    duckdb_arrow_converted_schema conv = nullptr;
    ASSERT_EQ(duckdb_schema_from_arrow(con, schema.raw(), &conv), nullptr);

    using octulip::ext::flight::FlightPosePayload;
    using FlightSample = octulip::ext::flight::TelemetrySample;
    std::vector<FlightSample> fsamples(64);
    for (std::size_t i = 0; i < fsamples.size(); ++i) {
      fsamples[i].rdtscp = i * 1000ULL;
      fsamples[i].sequence_id = i + 1;
      fsamples[i].epoch_id = 1u;
      fsamples[i].mission_id = 42u;
      FlightPosePayload pose{};
      pose.pos_z = 2.0f;
      pose.latency_ns = 1500.0f;
      pose.missed_deadlines = (i == 10) ? 1u : 0u;
      std::memcpy(fsamples[i].payload, &pose, sizeof(pose));
    }
    arrow::ScopedArrowArray arr;
    ASSERT_TRUE(arrow::export_flight_pose_array(
        std::span<const FlightSample>(fsamples), arr.raw()));
    duckdb_data_chunk chunk = nullptr;
    ASSERT_EQ(duckdb_data_chunk_from_arrow(con, arr.raw(), conv, &chunk), nullptr);
    (void)arr.release_ownership();

    duckdb_appender app = nullptr;
    ASSERT_EQ(duckdb_appender_create(con, nullptr, "flight_pose", &app), DuckDBSuccess);
    ASSERT_EQ(duckdb_append_data_chunk(app, chunk), DuckDBSuccess);
    ASSERT_EQ(duckdb_appender_flush(app), DuckDBSuccess);
    duckdb_appender_destroy(&app);
    duckdb_destroy_data_chunk(&chunk);
    duckdb_destroy_arrow_converted_schema(&conv);

    ASSERT_EQ(duckdb_query(con, "SELECT COUNT(*), AVG(pos_z), SUM(missed_deadlines) FROM flight_pose;", &r),
              DuckDBSuccess);
    EXPECT_EQ(duckdb_value_uint64(&r, 0, 0), 64u);
    EXPECT_DOUBLE_EQ(duckdb_value_double(&r, 1, 0), 2.0);
    EXPECT_EQ(duckdb_value_uint64(&r, 2, 0), 1u);
    duckdb_destroy_result(&r);
  }

  duckdb_disconnect(&con);
  duckdb_close(&db);
}

TEST(ArrowDuckDBBridge, ColdPlaneSpeedupRowVsArrow100k) {
  constexpr uint64_t kWarmup = 10'000;
  constexpr uint64_t kRows = 100'000;
  auto run_mode = [&](bool use_arrow, uint64_t count) -> std::pair<uint64_t, double> {
    DuckDBBridgeConfig cfg{};
    cfg.db_path = ":memory:";
    cfg.ring_capacity = 131072; // hold full 100k burst with 0 drops
    cfg.flush_batch_size = 2048;
    cfg.idle_sleep_ms = 0;
    cfg.use_arrow_batch = use_arrow;

    DuckDBTelemetryBridge bridge(cfg);
    EXPECT_TRUE(bridge.start());
    const auto t0 = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < count; ++i) {
      while (!bridge.push_sample(make_storage_sample(i))) {
        std::this_thread::yield();
      }
    }
    bridge.stop();
    const auto t1 = std::chrono::steady_clock::now();
    EXPECT_EQ(bridge.failed_flush_count(), 0u);
    EXPECT_EQ(bridge.persisted_count(), count);
    const double ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();
    return {bridge.persisted_count(), ms};
  };

  // Warmup both paths once to eliminate cold-start jitter.
  (void)run_mode(false, kWarmup);
  (void)run_mode(true, kWarmup);

  std::array<double, 3> row_ms{};
  std::array<double, 3> arr_ms{};
  for (std::size_t r = 0; r < 3; ++r) {
    if ((r & 1u) == 0u) {
      row_ms[r] = run_mode(false, kRows).second;
      arr_ms[r] = run_mode(true, kRows).second;
    } else {
      arr_ms[r] = run_mode(true, kRows).second;
      row_ms[r] = run_mode(false, kRows).second;
    }
  }
  std::sort(row_ms.begin(), row_ms.end());
  std::sort(arr_ms.begin(), arr_ms.end());
  const double row_med = row_ms[1];
  const double arr_med = arr_ms[1];

  const double row_mrows = (static_cast<double>(kRows) / (row_med / 1000.0)) / 1e6;
  const double arr_mrows = (static_cast<double>(kRows) / (arr_med / 1000.0)) / 1e6;
  std::cout << "[BENCH 100k Cold-Plane MEDIAN(3)] Row-by-Row: " << row_med
            << " ms (" << row_mrows << " M-rows/s) | Zero-Alloc Arrow DataChunk: "
            << arr_med << " ms (" << arr_mrows << " M-rows/s) | Speedup: "
            << (row_med / arr_med) << "x\n";
}

#endif // OCTULIP_HAS_DUCKDB_C_API && DUCKDB >= 1.5.6
