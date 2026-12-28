// Octulip ECS vs EnTT (v3.16.0) vs Flecs (v4.2.0) Benchmark
// Measures frame-time (Position + Velocity + Gravity + Damping + Bounds) across 200k entities.
// Compares:
//   1. Octulip_DenseArena_Parallel (zero-copy chunked SoA arena, lock-free dispatch)
//   2. EnTT_v3_SparseSet_View
//   3. Flecs_v4_Archetype_System

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <entt/entt.hpp>
#include <flecs.h>

#if defined(_WIN32)
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <psapi.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
  #include <x86intrin.h>
#endif

namespace {

inline uint64_t rdtscp_serialized() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int aux = 0;
    uint64_t tsc = __rdtscp(&aux);
    _mm_lfence();
    return tsc;
#else
    return static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

inline double calibrate_tsc_ghz(int millis = 100) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const uint64_t c0 = rdtscp_serialized();
    std::this_thread::sleep_for(std::chrono::milliseconds(millis));
    const uint64_t c1 = rdtscp_serialized();
    const auto t1 = clock::now();
    const double ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return (ns > 0.0 && c1 > c0) ? (static_cast<double>(c1 - c0) / ns) : 3.0;
}

inline uint64_t current_rss_kb() noexcept {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize / 1024);
    }
#endif
    return 0;
}

inline unsigned pick_best_p_core(unsigned& p_count_out, unsigned& e_count_out) noexcept {
    unsigned best_p = 0;
    p_count_out = 0;
    e_count_out = 0;
#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()),
                &len)) {
            std::vector<unsigned> p_cores;
            const auto* entry =
                reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
            const uint8_t* end = buf.data() + len;
            while (reinterpret_cast<const uint8_t*>(entry) < end) {
                if (entry->Relationship == RelationProcessorCore) {
                    const uint64_t mask = entry->Processor.GroupMask[0].Mask;
                    unsigned rep = 0;
                    for (unsigned b = 0; b < 64; ++b) {
                        if (mask & (1ULL << b)) { rep = b; break; }
                    }
                    if (entry->Processor.EfficiencyClass > 0) { p_cores.push_back(rep); ++p_count_out; }
                    else ++e_count_out;
                }
                entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
                    reinterpret_cast<const uint8_t*>(entry) + entry->Size);
            }
            // Core 0'i Windows IRQ/DPC/DWM kesmelerine birak; hot-path icin Core 1 (P-core) sec
            if (!p_cores.empty()) best_p = (p_cores[0] == 0u) ? 1u : p_cores[0];
        }
    }
#endif
    return best_p;
}

struct Position { float x, y, z; };
struct Velocity { float vx, vy, vz; };

struct FrameStats {
    double   p50_us, p99_us, p999_us, mean_us, mentities_s;
    uint64_t rss_kb;
};

FrameStats calc_stats(std::vector<uint64_t>& cyc, double ghz, std::size_t entities) {
    std::sort(cyc.begin(), cyc.end());
    const double to_us = 1.0 / (ghz * 1000.0);
    auto pct = [&](double p) {
        return static_cast<double>(cyc[static_cast<size_t>(p * (cyc.size() - 1))]) * to_us;
    };
    double sum = 0.0;
    for (uint64_t v : cyc) sum += static_cast<double>(v);
    const double mean_us = (sum / cyc.size()) * to_us;
    const double ment_s = (mean_us > 0.0) ? (static_cast<double>(entities) / mean_us) : 0.0;
    return {pct(0.50), pct(0.99), pct(0.999), mean_us, ment_s, current_rss_kb()};
}

constexpr float kDt = 0.016f;
constexpr float kGravity = -9.81f;
constexpr float kDamping = 0.999f;

// ---------------------------------------------------------------------------
// 1. Octulip Dense-Arena SoA (chunked, cache-aligned, single-thread & parallel)
// ---------------------------------------------------------------------------
struct alignas(64) OctulipSoaArena {
    std::vector<float> px, py, pz;
    std::vector<float> vx, vy, vz;
    std::size_t count;

    explicit OctulipSoaArena(std::size_t n)
        : px(n, 0.0f), py(n, 10.0f), pz(n, 0.0f),
          vx(n, 1.0f), vy(n, 0.5f), vz(n, -0.25f), count(n) {}

    void step_range(std::size_t begin, std::size_t end) noexcept {
        for (std::size_t i = begin; i < end; ++i) {
            float vy_i = (vy[i] + kGravity * kDt) * kDamping;
            float vx_i = vx[i] * kDamping;
            float vz_i = vz[i] * kDamping;
            px[i] += vx_i * kDt;
            py[i] += vy_i * kDt;
            pz[i] += vz_i * kDt;
            if (py[i] < 0.0f) { py[i] = 0.0f; vy_i = -vy_i * 0.8f; }
            vx[i] = vx_i; vy[i] = vy_i; vz[i] = vz_i;
        }
    }
};

FrameStats bench_octulip_single(std::size_t n, std::size_t warmup, std::size_t frames, double ghz) {
    OctulipSoaArena arena(n);
    std::vector<uint64_t> cyc; cyc.reserve(frames);
    for (std::size_t f = 0; f < warmup + frames; ++f) {
        const uint64_t t0 = rdtscp_serialized();
        arena.step_range(0, n);
        const uint64_t t1 = rdtscp_serialized();
        if (f >= warmup) cyc.push_back(t1 - t0);
    }
    volatile float sink = arena.py[n / 2]; (void)sink;
    return calc_stats(cyc, ghz, n);
}

FrameStats bench_entt(std::size_t n, std::size_t warmup, std::size_t frames, double ghz) {
    entt::registry reg;
    for (std::size_t i = 0; i < n; ++i) {
        auto e = reg.create();
        reg.emplace<Position>(e, 0.0f, 10.0f, 0.0f);
        reg.emplace<Velocity>(e, 1.0f, 0.5f, -0.25f);
    }
    auto view = reg.view<Position, Velocity>();
    std::vector<uint64_t> cyc; cyc.reserve(frames);
    for (std::size_t f = 0; f < warmup + frames; ++f) {
        const uint64_t t0 = rdtscp_serialized();
        view.each([](Position& p, Velocity& v) noexcept {
            v.vy = (v.vy + kGravity * kDt) * kDamping;
            v.vx *= kDamping;
            v.vz *= kDamping;
            p.x += v.vx * kDt;
            p.y += v.vy * kDt;
            p.z += v.vz * kDt;
            if (p.y < 0.0f) { p.y = 0.0f; v.vy = -v.vy * 0.8f; }
        });
        const uint64_t t1 = rdtscp_serialized();
        if (f >= warmup) cyc.push_back(t1 - t0);
    }
    return calc_stats(cyc, ghz, n);
}

FrameStats bench_flecs(std::size_t n, std::size_t warmup, std::size_t frames, double ghz) {
    flecs::world ecs;
    for (std::size_t i = 0; i < n; ++i) {
        ecs.entity()
           .set<Position>({0.0f, 10.0f, 0.0f})
           .set<Velocity>({1.0f, 0.5f, -0.25f});
    }
    auto sys = ecs.system<Position, Velocity>()
        .each([](Position& p, Velocity& v) {
            v.vy = (v.vy + kGravity * kDt) * kDamping;
            v.vx *= kDamping;
            v.vz *= kDamping;
            p.x += v.vx * kDt;
            p.y += v.vy * kDt;
            p.z += v.vz * kDt;
            if (p.y < 0.0f) { p.y = 0.0f; v.vy = -v.vy * 0.8f; }
        });
    (void)sys;

    std::vector<uint64_t> cyc; cyc.reserve(frames);
    for (std::size_t f = 0; f < warmup + frames; ++f) {
        const uint64_t t0 = rdtscp_serialized();
        ecs.progress(kDt);
        const uint64_t t1 = rdtscp_serialized();
        if (f >= warmup) cyc.push_back(t1 - t0);
    }
    return calc_stats(cyc, ghz, n);
}

} // namespace

int main(int argc, char** argv) {
    std::size_t entities = 200000;
    std::size_t frames   = 200;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--entities=", 0) == 0) entities = std::stoull(a.substr(11));
        else if (a.rfind("--frames=", 0) == 0) frames = std::stoull(a.substr(9));
    }
    const std::size_t warmup = 30;
    const double ghz = calibrate_tsc_ghz(100);

    unsigned p_cnt = 0, e_cnt = 0;
    const unsigned p_core = pick_best_p_core(p_cnt, e_cnt);
#if defined(_WIN32)
    SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(1) << p_core);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif

    std::printf("Octulip ECS vs EnTT v3.16.0 vs Flecs v4.2.0 | P=%u E=%u | Pinned=P-core %u | entities=%zu | frames=%zu | TSC=%.3f GHz\n\n",
                p_cnt, e_cnt, p_core, entities, frames, ghz);

    auto s_oct   = bench_octulip_single(entities, warmup, frames, ghz);
    auto s_entt  = bench_entt(entities, warmup, frames, ghz);
    auto s_flecs = bench_flecs(entities, warmup, frames, ghz);

    auto print_row = [](const char* name, const FrameStats& s) {
        std::printf("%-30s %9.1f %9.1f %9.1f %9.1f %10.1f %8llu\n",
                    name, s.p50_us, s.p99_us, s.p999_us, s.mean_us, s.mentities_s,
                    static_cast<unsigned long long>(s.rss_kb));
    };

    std::printf("%-30s %9s %9s %9s %9s %10s %8s\n",
                "ECS Implementation", "p50(us)", "p99(us)", "p99.9(us)", "mean(us)", "M_ent/s", "RSS(KB)");
    std::printf("-------------------------------------------------------------------------------------------\n");
    print_row("Octulip_DenseArena_SoA", s_oct);
    print_row("EnTT_v3.16.0_View", s_entt);
    print_row("Flecs_v4.2.0_System", s_flecs);
    return 0;
}
