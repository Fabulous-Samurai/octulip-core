#pragma once

// ============================================================================
// include/flight_telemetry/octulip/ext/telemetry_sample.hpp
// Octulip v2.6 — 64B cache-line aligned POD sample for black-box telemetry.
// Promoted from private extension to public octulip-core per ADR-0003.
// ============================================================================

#include <cstdint>
#include <type_traits>

namespace octulip::ext::flight {

enum class SampleFlags : uint16_t {
  None = 0,
  EpochStart = 1u << 0,
  EpochEnd = 1u << 1,
  ShieldActive = 1u << 2,
  MissionDone = 1u << 3,
  CrashMarker = 1u << 4,
};

inline constexpr uint32_t kPayloadSchemaRaw = 0u;
inline constexpr uint32_t kPayloadSchemaFlightPose = 1u;
inline constexpr uint32_t kPayloadSchemaCoreMetrics = 2u;
inline constexpr uint32_t kPayloadSchemaFlightState = 3u;

struct alignas(64) TelemetrySample {
  uint64_t rdtscp{0};
  uint64_t sequence_id{0};
  uint32_t epoch_id{0};
  uint32_t mission_id{0};
  uint16_t channel_id{0};
  uint16_t flags{0};
  uint32_t reserved{0}; // Payload schema tag (kPayloadSchema*)
  uint8_t payload[32]{};
};

// 32-byte structured payload for kPayloadSchemaFlightPose (reserved == 1).
struct FlightPosePayload {
  float pos_x{0.0f};
  float pos_y{0.0f};
  float pos_z{0.0f};
  float latency_ns{0.0f};
  float cross_track_cm{0.0f};
  uint32_t q3_edge_mask{0u};
  float speed_mps{0.0f};
  uint32_t missed_deadlines{0u};
};
static_assert(sizeof(FlightPosePayload) == 32,
              "FlightPosePayload must be exactly 32 bytes");
static_assert(std::is_trivially_copyable_v<FlightPosePayload>,
              "FlightPosePayload must be trivially copyable");

// 32-byte structured payload for kPayloadSchemaCoreMetrics (reserved == 2).
struct CoreMetricsPayload {
  uint64_t orders_processed{0u};
  float petal_slab_utilization_pct{0.0f};
  float buffer_shield_hwm_pct{0.0f};
  float lob_throughput_m_ord_s{0.0f};
  float latency_p99_9_ns{0.0f};
  uint32_t lob_mode{0u};
  uint32_t flags_extra{0u};
};
static_assert(sizeof(CoreMetricsPayload) == 32,
              "CoreMetricsPayload must be exactly 32 bytes");
static_assert(std::is_trivially_copyable_v<CoreMetricsPayload>,
              "CoreMetricsPayload must be trivially copyable");

// 32-byte structured payload for kPayloadSchemaFlightState (reserved == 3).
struct FlightStatePayload {
  uint32_t drone_id{0u};
  uint32_t cargo_state{0u}; // 0=EMPTY, 1=CARRYING, 2=DROPPED
  uint64_t checkpoint_id{0u};
  float alt_m{0.0f};
  float err_cm{0.0f};
  uint8_t pad[8]{};
};
static_assert(sizeof(FlightStatePayload) == 32,
              "FlightStatePayload must be exactly 32 bytes");
static_assert(std::is_trivially_copyable_v<FlightStatePayload>,
              "FlightStatePayload must be trivially copyable");

static_assert(alignof(TelemetrySample) == 64,
              "TelemetrySample must be 64B aligned");
static_assert(sizeof(TelemetrySample) == 64,
              "TelemetrySample must be exactly 64 bytes");
static_assert(std::is_standard_layout_v<TelemetrySample>,
              "TelemetrySample must be standard-layout");
static_assert(std::is_trivially_copyable_v<TelemetrySample>,
              "TelemetrySample must be trivially copyable");

} // namespace octulip::ext::flight
