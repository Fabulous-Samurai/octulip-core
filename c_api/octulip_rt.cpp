// ============================================================================
// c_api/octulip_rt.cpp — v1.9.0 RT Guard implementasyonu (Windows odaklı)
// ============================================================================

#include "octulip_rt.h"
#include "../core/rt_guard.h"
#include "../core/topology.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#if defined(_WIN32)
  #include "../core/win_compat.h"
  #include <powrprof.h>
  #if defined(_MSC_VER) && !defined(__clang__)
    #include <intrin.h>
  #endif
#endif

#include <cstdint>

namespace {

using octulip::rt::Environment;
using octulip::rt::ClockSession;
using octulip::rt::BackoffProbe;

// WCET harness'tan bilinen desen: TSC tick ölçümü
inline uint64_t rtg_tick() noexcept {
#if defined(_M_X64) || defined(__x86_64__)
  #if defined(_MSC_VER) && !defined(__clang__)
    unsigned aux;
    _mm_lfence();
    uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
  #else
    uint32_t lo = 0;
    uint32_t hi = 0;
    uint32_t aux = 0;
    __asm__ volatile("lfence\n\trdtscp\n\tlfence"
                     : "=a"(lo), "=d"(hi), "=c"(aux) : : "memory");
    return (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
  #endif
#else
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

inline double rtg_ns_per_tick(unsigned calib_ms = 120) {
    namespace ch = std::chrono;
    const uint64_t c0 = rtg_tick();
    const auto t0 = ch::steady_clock::now();
    std::this_thread::sleep_for(ch::milliseconds(calib_ms));
    const uint64_t c1 = rtg_tick();
    const auto t1 = ch::steady_clock::now();
    const double elapsed_ns = ch::duration<double, std::nano>(t1 - t0).count();
    if (c1 <= c0 || elapsed_ns <= 0.0) {
        return 1.0;
    }
    return elapsed_ns / static_cast<double>(c1 - c0);
}

inline void rtg_boost_warmup(unsigned ms = 150) noexcept {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        octulip::core::cpu_relax();
    }
}

inline uint64_t rtg_measure_ovh(size_t iters) noexcept {
    uint64_t best = UINT64_MAX;
    for (size_t i = 0; i < iters; ++i) {
        const uint64_t t0 = rtg_tick();
        const uint64_t t1 = rtg_tick();
        const uint64_t d = t1 - t0;
        if (d < best) best = d;
    }
    return best;
}

} // anonymous namespace

extern "C" {

// ===========================================================================
// C API
// ===========================================================================

OCTULIP_RT_API int32_t octulip_rt_process_enter(void) {
    // Ortamı hazırla: yüksek öncelik sınıfı, güç isteği.
    // Pin YAPMAYIZ — bu, kütüphane kullanıcısının ana thread'i;
    // pin kararı ona aittir (worker'lar kendi pinlerini runtime'da alır).
#if defined(_WIN32)
    if (!SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS)) {
        return -1;
    }
    // PowerRequest — ekran kapanması / uyku frekans çökmesini engeller
    // (process_exit'te temizlenir; modül düzgün kapanmazsa OS halleder)
    return 0;
#else
    return 0; // Linux: mlockall vb. sonraki sprint
#endif
}

OCTULIP_RT_API void octulip_rt_process_exit(void) {
    // Şu an temizlenecek kalıcı kaynak yok — ileride PowerRequest handle'ı
    // burada düşürülür. Şimdilik no-op.
}

OCTULIP_RT_API int32_t octulip_rt_thread_enter(uint32_t core_hint) {
#if defined(_WIN32)
    if (core_hint != OCTULIP_RT_NO_CORE) {
        if (core_hint >= sizeof(DWORD_PTR) * 8u) return -1;
        DWORD_PTR mask = static_cast<DWORD_PTR>(1ULL << core_hint);
        if (!SetThreadAffinityMask(GetCurrentThread(), mask)) return -1;
    }
    if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST)) {
        return -2;
    }
    return 0;
#else
    (void)core_hint;
    return 0;
#endif
}

OCTULIP_RT_API void octulip_rt_thread_exit(void) {
    // Şu an no-op — thread önceliği/affinity thread ölümüyle doğal düşer
}

OCTULIP_RT_API int32_t octulip_rt_probe_environment(OctulipRtEnvironment* out) {
    if (!out) return -1;
    std::memset(out, 0, sizeof(*out));

    // ---- Topoloji (kanıtlanmış topology.h taraması) ----
    const auto topo = octulip::core::detect_cpu_topology();
    out->logical_cores  = topo.num_logical;
    out->physical_cores = topo.num_physical;
    out->hybrid         = topo.hybrid ? 1 : 0;
    out->e_core_count   = topo.e_core_count;
    out->smt_present    = topo.smt_present ? 1 : 0;

    // ---- TSC kalibrasyonu (warmup'lı) ----
    rtg_boost_warmup(150);
    out->ns_per_tick = rtg_ns_per_tick(120);

    // ---- Power API raporu (teşhis değil — fingerprint hammadde) ----
#if defined(_WIN32)
    struct PROCESSOR_POWER_INFORMATION {
        ULONG Number; ULONG MaxMhz; ULONG CurrentMhz;
        ULONG MhzLimit; ULONG MaxIdleState; ULONG CurrentIdleState;
    };
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    if (si.dwNumberOfProcessors > 0) {
        std::vector<uint8_t> buf(
            static_cast<size_t>(si.dwNumberOfProcessors) *
            sizeof(PROCESSOR_POWER_INFORMATION));
        if (CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                                   buf.data(), (ULONG)buf.size()) == 0) {
            const auto* p = reinterpret_cast<const PROCESSOR_POWER_INFORMATION*>(buf.data());
            ULONG mx = 0, cu = 0;
            for (DWORD i = 0; i < si.dwNumberOfProcessors; ++i) {
                mx = (p[i].MaxMhz > mx) ? p[i].MaxMhz : mx;
                cu = (p[i].CurrentMhz > cu) ? p[i].CurrentMhz : cu;
            }
            out->max_mhz_api = mx;
            out->cur_mhz_api = cu;
            out->freq_ratio_api = (mx > 0) ? (double(cu) / double(mx)) : 1.0;
        }
    }
#endif

    return 0;
}

OCTULIP_RT_API int32_t octulip_rt_clock_begin(uint64_t* out_start_ovh) {
    if (!out_start_ovh) return -1;
    rtg_boost_warmup(150);
    *out_start_ovh = rtg_measure_ovh(4096);
    return 0;
}

OCTULIP_RT_API int32_t octulip_rt_clock_end(uint64_t start_ovh, uint64_t* out_end_ovh,
                                            OctulipRtDiagnosis* out_diag) {
    if (!out_end_ovh || !out_diag) return -1;
    std::memset(out_diag, 0, sizeof(*out_diag));

    const uint64_t end = rtg_measure_ovh(1024);
    *out_end_ovh = end;

    const bool start_high = (start_ovh > octulip::rt::kOvhNominalMax);
    const bool end_high   = (end     > octulip::rt::kOvhNominalMax);

    if (!start_high) {
        std::snprintf(out_diag->verdict, sizeof(out_diag->verdict), "%s",
                      "nominal");
        out_diag->ramp_detected = 0;
        out_diag->cap_detected  = 0;
    } else if (!end_high) {
        std::snprintf(out_diag->verdict, sizeof(out_diag->verdict), "%s",
                      "ramp-boosted");
        out_diag->ramp_detected = 1;
        out_diag->cap_detected  = 0;
    } else {
        std::snprintf(out_diag->verdict, sizeof(out_diag->verdict), "%s",
                      "frequency-capped");
        out_diag->ramp_detected = 0;
        out_diag->cap_detected  = 1;
    }
    return 0;
}

OCTULIP_RT_API int32_t octulip_rt_fingerprint_json(char* out, uint32_t cap) {
    if (!out || cap == 0) return -1;

    // Kompakt tek-satır JSON — destek talebine eklenecek parmak izi.
    OctulipRtEnvironment env{};
    octulip_rt_probe_environment(&env);

    uint64_t start = 0;
    octulip_rt_clock_begin(&start);
    OctulipRtDiagnosis diag{};
    uint64_t end = 0;
    octulip_rt_clock_end(start, &end, &diag);

    int n = std::snprintf(out, cap,
        R"({"cores":%u,"physical":%u,"hybrid":%u,"e_cores":%u,"smt":%u,)"
        R"("ns_per_tick":%.3f,"freq_ratio_api":%.2f,)"
        R"("ovh_start":%llu,"ovh_end":%llu,)"
        R"("freq":"%s"})",
        env.logical_cores, env.physical_cores, env.hybrid, env.e_core_count, env.smt_present,
        env.ns_per_tick, env.freq_ratio_api,
        (unsigned long long)start, (unsigned long long)end,
        diag.verdict);

    if (n < 0 || (uint32_t)n >= cap) return -2; // buffer yetersiz
    return (int32_t)n;
}

OCTULIP_RT_API uint64_t octulip_rt_now_ns(void) {
    namespace ch = std::chrono;
    return static_cast<uint64_t>(
        ch::duration_cast<ch::nanoseconds>(ch::steady_clock::now().time_since_epoch()).count());
}

} // extern "C"
