#pragma once

// ============================================================================
// include/version.hpp — Single Source of Truth (Semantic Versioning)
// ============================================================================

#define OCTULIP_VERSION_MAJOR 2
#define OCTULIP_VERSION_MINOR 3
#define OCTULIP_VERSION_PATCH 0
#define OCTULIP_VERSION_STRING "2.3.0"

namespace octulip {

inline constexpr int kVersionMajor = OCTULIP_VERSION_MAJOR;
inline constexpr int kVersionMinor = OCTULIP_VERSION_MINOR;
inline constexpr int kVersionPatch = OCTULIP_VERSION_PATCH;
inline constexpr const char* kVersionString = OCTULIP_VERSION_STRING;

} // namespace octulip
