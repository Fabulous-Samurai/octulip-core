#pragma once

// ============================================================================
// extensions/flight_telemetry/include/octulip/ext/telemetry_sample.hpp
// Octulip v2.3.0 — 64B cache-line aligned POD sample for black-box telemetry.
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

struct alignas(64) TelemetrySample {
  uint64_t rdtscp{0};
  uint64_t sequence_id{0};
  uint32_t epoch_id{0};
  uint32_t mission_id{0};
  uint16_t channel_id{0};
  uint16_t flags{0};
  uint32_t reserved{0};
  uint8_t payload[32]{};
};

static_assert(alignof(TelemetrySample) == 64,
              "TelemetrySample must be 64B aligned");
static_assert(sizeof(TelemetrySample) == 64,
              "TelemetrySample must be exactly 64 bytes");
static_assert(std::is_standard_layout_v<TelemetrySample>,
              "TelemetrySample must be standard-layout");
static_assert(std::is_trivially_copyable_v<TelemetrySample>,
              "TelemetrySample must be trivially copyable");

} // namespace octulip::ext::flight
