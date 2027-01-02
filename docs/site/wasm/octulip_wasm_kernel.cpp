// ============================================================================
// Octulip Core v2.6.0 — Browser WebAssembly C++26 Freestanding Kernel
//
// Zero-dependency freestanding C++26 compilation unit implementing Octulip's
// 8-pool x 3-petal (24 petals) SPSC Tulip triple-buffered state machine and
// Q3 hypercube XOR adjacency routing (pool ^ (1u << edge)) for live browser
// execution with zero-copy linear memory handoff to Three.js / WebGPU.
//
// Build (Clang 23 + wasm-ld, zero Emscripten required):
//   clang++ --target=wasm32 -std=c++26 -O3 -msimd128 -fno-exceptions -fno-rtti \
//     -nostdlib -Wl,--no-entry -Wl,--export-dynamic \
//     docs/site/wasm/octulip_wasm_kernel.cpp \
//     -o docs/site/public/wasm/octulip_core.wasm
// ============================================================================

#include <stdint.h>
#include <stddef.h>

#define OCTULIP_WASM_EXPORT __attribute__((visibility("default")))

namespace octulip::wasm {

inline constexpr uint32_t kPoolCount      = 8;
inline constexpr uint32_t kPetalsPerPool  = 3;
inline constexpr uint32_t kTotalPetals    = kPoolCount * kPetalsPerPool; // 24
inline constexpr uint32_t kWaveSamples    = 64;
inline constexpr uint32_t kEdgesPerPool   = 3;

// Compile-time verified Q3 hypercube XOR neighbor resolver (matches supervisor/topology_matrix.hpp)
[[nodiscard]] constexpr uint32_t q3_neighbor(uint32_t pool_id, uint32_t edge_index) noexcept {
    return (pool_id & (kPoolCount - 1u)) ^ (1u << (edge_index % kEdgesPerPool));
}

static_assert(q3_neighbor(0, 0) == 1 && q3_neighbor(0, 1) == 2 && q3_neighbor(0, 2) == 4,
              "Q3 XOR adjacency mismatch for Pool 0");
static_assert(q3_neighbor(7, 0) == 6 && q3_neighbor(7, 1) == 5 && q3_neighbor(7, 2) == 3,
              "Q3 XOR adjacency mismatch for Pool 7");

// Cache-line isolated petal slot (matches SpscTulipSupervisor::PetalSlot)
struct alignas(64) PetalSlot {
    uint32_t state;      // 0 = Empty/Idle, 1 = Feed(Writing), 2 = Grain(Ready), 3 = Harvest(Reading)
    uint32_t epoch;
    uint32_t checksum;
    uint32_t q3_hops;
};
static_assert(sizeof(PetalSlot) == 64 && alignof(PetalSlot) == 64, "PetalSlot must be 64B aligned");

struct alignas(64) TulipPool {
    PetalSlot slots[kPetalsPerPool];
    uint32_t feed_cursor;
    uint32_t grain_cursor;
    uint32_t harvest_cursor;
    uint32_t swap_count;
};

// Contiguous zero-copy telemetry block read directly from WASM linear memory by JS/Three.js
struct alignas(64) TelemetryBlock {
    uint32_t total_swaps_lo;
    uint32_t total_swaps_hi;
    uint32_t total_q3_hops;
    uint32_t rmw_instructions;   // Always 0 in SPSC Tulip mode
    uint32_t active_petals;
    uint32_t chaos_level;        // 0..100
    uint32_t last_batch_iters;
    uint32_t checksum_acc;
    // 24 petal states [0..3] for direct 3D petal visualization
    uint32_t petal_states[kTotalPetals];
    // 8 pool heat values [0.0..1.0] for Bezier conduits & terrain
    float pool_heat[kPoolCount];
    // 64-sample live oscilloscope waveform [-1.0..1.0] driven by real C++26 execution
    float waveform[kWaveSamples];
};

static TulipPool g_pools[kPoolCount];
static TelemetryBlock g_telemetry;
static uint32_t g_rng_state = 0x9E3779B9u;
static uint32_t g_wave_cursor = 0;

static inline uint32_t xorshift32() noexcept {
    uint32_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng_state = x;
    return x;
}

static inline uint32_t next_slot(uint32_t idx) noexcept {
    return idx == 2u ? 0u : idx + 1u;
}

static inline void add_u64_swaps(uint32_t delta) noexcept {
    const uint32_t prev = g_telemetry.total_swaps_lo;
    g_telemetry.total_swaps_lo = prev + delta;
    if (g_telemetry.total_swaps_lo < prev) {
        g_telemetry.total_swaps_hi += 1u;
    }
}

static void sync_telemetry_snapshot() noexcept {
    uint32_t active = 0;
    for (uint32_t p = 0; p < kPoolCount; ++p) {
        uint32_t pool_active = 0;
        for (uint32_t s = 0; s < kPetalsPerPool; ++s) {
            const uint32_t st = g_pools[p].slots[s].state;
            g_telemetry.petal_states[p * kPetalsPerPool + s] = st;
            if (st != 0u) {
                ++active;
                ++pool_active;
            }
        }
        const float target_heat = static_cast<float>(pool_active) / 3.0f;
        g_telemetry.pool_heat[p] = g_telemetry.pool_heat[p] * 0.72f + target_heat * 0.28f;
    }
    g_telemetry.active_petals = active;
}

} // namespace octulip::wasm

extern "C" {

OCTULIP_WASM_EXPORT void octulip_init() noexcept {
    using namespace octulip::wasm;
    g_rng_state = 0x9E3779B9u;
    g_wave_cursor = 0;
    g_telemetry.total_swaps_lo = 0;
    g_telemetry.total_swaps_hi = 0;
    g_telemetry.total_q3_hops = 0;
    g_telemetry.rmw_instructions = 0;
    g_telemetry.active_petals = 0;
    g_telemetry.chaos_level = 0;
    g_telemetry.last_batch_iters = 0;
    g_telemetry.checksum_acc = 0x2600u;

    for (uint32_t p = 0; p < kPoolCount; ++p) {
        g_pools[p].feed_cursor = 2;
        g_pools[p].grain_cursor = 1;
        g_pools[p].harvest_cursor = 0;
        g_pools[p].swap_count = 0;
        g_telemetry.pool_heat[p] = 0.0f;
        for (uint32_t s = 0; s < kPetalsPerPool; ++s) {
            g_pools[p].slots[s].state = (s == 0u) ? 3u : (s == 1u ? 2u : 0u);
            g_pools[p].slots[s].epoch = 1u;
            g_pools[p].slots[s].checksum = (p << 8) | s;
            g_pools[p].slots[s].q3_hops = 0u;
        }
    }
    for (uint32_t i = 0; i < kWaveSamples; ++i) {
        g_telemetry.waveform[i] = 0.0f;
    }
    sync_telemetry_snapshot();
}

// Execute `iterations` real deterministic SPSC Tulip PetalSwaps + Q3 XOR neighbor hops
OCTULIP_WASM_EXPORT uint32_t octulip_step(uint32_t iterations, uint32_t chaos_level, uint32_t q3_enabled) noexcept {
    using namespace octulip::wasm;
    if (iterations == 0u) iterations = 1u;
    if (iterations > 250000u) iterations = 250000u;
    if (chaos_level > 100u) chaos_level = 100u;

    g_telemetry.chaos_level = chaos_level;
    g_telemetry.last_batch_iters = iterations;

    uint32_t acc = g_telemetry.checksum_acc;
    uint32_t swaps_done = 0;
    uint32_t hops_done = 0;

    for (uint32_t i = 0; i < iterations; ++i) {
        const uint32_t p = (i + (chaos_level > 0u ? (xorshift32() & 7u) : 0u)) & 7u;
        TulipPool& pool = g_pools[p];

        // 1. Feed stage (0 -> 1 -> 2)
        PetalSlot& feed_slot = pool.slots[pool.feed_cursor];
        if (feed_slot.state == 0u) {
            feed_slot.state = 1u;
            feed_slot.epoch += 1u;
            feed_slot.checksum = (feed_slot.checksum * 1664525u + 1013904223u) ^ acc;
            feed_slot.state = 2u; // commit_feed (release)
            pool.feed_cursor = next_slot(pool.feed_cursor);
            acc ^= feed_slot.checksum;
            ++swaps_done;
        }

        // 2. Grain stage (2 -> 3) with optional Q3 hypercube XOR neighbor steal/hop
        PetalSlot& grain_slot = pool.slots[pool.grain_cursor];
        if (grain_slot.state == 2u) {
            grain_slot.state = 3u;
            if (q3_enabled != 0u) {
                const uint32_t edge = (i + p) % kEdgesPerPool;
                const uint32_t nbr = q3_neighbor(p, edge);
                g_pools[nbr].slots[pool.grain_cursor].q3_hops += 1u;
                acc ^= (nbr << 4) ^ edge;
                ++hops_done;
            }
            pool.grain_cursor = next_slot(pool.grain_cursor);
            pool.swap_count += 1u;
        }

        // 3. Harvest stage (3 -> 0)
        PetalSlot& harvest_slot = pool.slots[pool.harvest_cursor];
        if (harvest_slot.state == 3u) {
            acc = (acc << 5) ^ (acc >> 3) ^ harvest_slot.epoch;
            harvest_slot.state = 0u;
            pool.harvest_cursor = next_slot(pool.harvest_cursor);
        }
    }

    g_telemetry.checksum_acc = acc;
    add_u64_swaps(swaps_done);
    g_telemetry.total_q3_hops += hops_done;

    // Push normalized execution jitter/energy sample into live 64-sample ring waveform
    const float norm_hash = static_cast<float>(static_cast<int32_t>(acc & 0xFFFFu) - 32768) / 32768.0f;
    const float chaos_amp = 0.22f + (static_cast<float>(chaos_level) / 100.0f) * 0.78f;
    const float sample = norm_hash * chaos_amp;
    g_telemetry.waveform[g_wave_cursor] = sample;
    g_wave_cursor = (g_wave_cursor + 1u) & (kWaveSamples - 1u);

    sync_telemetry_snapshot();
    return swaps_done;
}

OCTULIP_WASM_EXPORT const void* octulip_get_telemetry_ptr() noexcept {
    return &octulip::wasm::g_telemetry;
}

OCTULIP_WASM_EXPORT uint32_t octulip_get_telemetry_size() noexcept {
    return static_cast<uint32_t>(sizeof(octulip::wasm::TelemetryBlock));
}

OCTULIP_WASM_EXPORT uint32_t octulip_get_wave_cursor() noexcept {
    return octulip::wasm::g_wave_cursor;
}

OCTULIP_WASM_EXPORT uint32_t octulip_q3_neighbor(uint32_t pool_id, uint32_t edge_index) noexcept {
    return octulip::wasm::q3_neighbor(pool_id, edge_index);
}

} // extern "C"
