#pragma once

// ============================================================================
// include/version.hpp — Central Version, ABI & Feature Single Source of Truth
//
// Preserves C preprocessor compatibility and zero external dependencies while
// providing constexpr C++20/26 comparison, ABI contract, and build-feature
// introspection.
// ============================================================================

#define OCTULIP_VERSION_MAJOR 2
#define OCTULIP_VERSION_MINOR 6
#define OCTULIP_VERSION_PATCH 0
#define OCTULIP_VERSION_STRING "2.6.0"

#define OCTULIP_VERSION_ENCODE(maj, min, pat)                                  \
  (((maj) * 10000) + ((min) * 100) + (pat))
#define OCTULIP_VERSION_NUMBER                                                 \
  OCTULIP_VERSION_ENCODE(OCTULIP_VERSION_MAJOR, OCTULIP_VERSION_MINOR,         \
                         OCTULIP_VERSION_PATCH)
#define OCTULIP_VERSION_AT_LEAST(maj, min, pat)                                \
  (OCTULIP_VERSION_NUMBER >= OCTULIP_VERSION_ENCODE(maj, min, pat))

// Frozen binary/telemetry ABI contracts (major*100 + minor)
#define OCTULIP_ABI_VERSION 206
#define OCTULIP_TELEMETRY_ABI_BYTES 56
#define OCTULIP_FLIGHT_SAMPLE_BYTES 64

#ifdef __cplusplus

#include <compare>
#include <string_view>

namespace octulip {

struct Version {
  int major{0};
  int minor{0};
  int patch{0};

  [[nodiscard]] constexpr auto
  operator<=>(const Version &) const noexcept = default;

  [[nodiscard]] constexpr int encoded() const noexcept {
    return OCTULIP_VERSION_ENCODE(major, minor, patch);
  }

  [[nodiscard]] constexpr bool at_least(int maj, int min,
                                        int pat) const noexcept {
    return encoded() >= OCTULIP_VERSION_ENCODE(maj, min, pat);
  }
};

struct BuildFeatures {
  bool experimental{false};
  bool flight_telemetry{true};
  bool arrow_c_data{true};
};

inline constexpr int kVersionMajor = OCTULIP_VERSION_MAJOR;
inline constexpr int kVersionMinor = OCTULIP_VERSION_MINOR;
inline constexpr int kVersionPatch = OCTULIP_VERSION_PATCH;
inline constexpr const char *kVersionString = OCTULIP_VERSION_STRING;
inline constexpr std::string_view kVersionView{OCTULIP_VERSION_STRING};
inline constexpr Version kVersion{OCTULIP_VERSION_MAJOR, OCTULIP_VERSION_MINOR,
                                  OCTULIP_VERSION_PATCH};
inline constexpr int kAbiVersion = OCTULIP_ABI_VERSION;
inline constexpr int kTelemetryAbiBytes = OCTULIP_TELEMETRY_ABI_BYTES;
inline constexpr int kFlightSampleBytes = OCTULIP_FLIGHT_SAMPLE_BYTES;

inline constexpr BuildFeatures kBuildFeatures{
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
    .experimental = true,
#else
    .experimental = false,
#endif
    .flight_telemetry = true,
    .arrow_c_data = true,
};

} // namespace octulip

#endif // __cplusplus
