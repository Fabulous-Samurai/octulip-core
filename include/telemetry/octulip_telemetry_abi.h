#pragma once

// ============================================================================
// include/telemetry/octulip_telemetry_abi.h — Stable C-ABI Snapshot Contract
//
// Designed for zero-copy sharing with external visualizers (Tracy, RmlUi + Zig)
// without exposing internal C++26 headers or Tracy dependencies.
// ============================================================================

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctulipTelemetrySnapshot {
    uint64_t epoch_id;
    uint64_t orders_processed;
    double   petal_slab_utilization_pct;
    double   buffer_shield_hwm_pct;
    double   lob_throughput_m_ord_s;
    double   latency_p99_9_ns;
    uint32_t lob_mode;      /* 0 = Linear, 1 = Bitmap2L */
    uint32_t shield_active; /* 0 = Normal, 1 = HWM >= 85% Shield Active */
} OctulipTelemetrySnapshot;

#ifdef __cplusplus
} /* extern "C" */

static_assert(sizeof(OctulipTelemetrySnapshot) == 56,
              "OctulipTelemetrySnapshot C-ABI size contract violated");
static_assert(alignof(OctulipTelemetrySnapshot) == 8,
              "OctulipTelemetrySnapshot C-ABI alignment contract violated");
#endif
