// ============================================================================
// tests/benchmark_wcet.cpp — v1.9.0-r6.3 "Deterministic Latency" WCET Harness
//
// r6.3: KAPİ KALİBRASYON NOTLARI + bandit kapısı.
//   Her kapının yanında KANIT kaydı var: hangi koşudan, hangi ölçümden
//   türetildi. Kural: kapı = ölçülen p99 * ~1.3-1.7 marj. Kapı aşımı artık
//   her zaman GERÇEK regresyon sinyalidir (ortam faktörleri LOWFREQ
//   guard'la ayrıştırılır).
//
//   Bandit (r6.3): ilk ölçüm p50=138.8ns / p99=146.5ns (nominal koşu,
//   ovh=83). kGateBandit = 200ns (1.36x marj). Not: 8 kol x 16 boyut
//   matematigi (128 mul + 8 sqrt) bu bandi URETIR — kod sisman degil.
//
// r6.2: BOOST WARMUP + iki-noktali ovh.
//   r6.1'in kopr noktasi (3 kosuyla kanitlandi): ovh olcumu test BASINDA
//   yapiliyordu; cekirdek park/ramp durumundaysa ovh >150 tick gorunup
//   LOWFREQ false-positive uretiyordu. Fix:
//     1) ovh olcumunden once 150ms wall-clock spin warmup (pinli cekirdegi
//        boost'a zorlar — ramp kapanir),
//     2) koşu SONunda ikinci ovh okumasi (baslangic-yuksek / son-dusuk =
//        ramp kaniti; her ikisi yuksek = gercek cap).
//   Sahada dogrulandi: ramp koşusu (219->87 tick), cap koşusu (323->251
//   sabit), nominal koşu (83/87). Üç rejim de ayrışıyor.
//
//   1b: clear'suz swap bloğu — README'nin ikinci allocator sayısı.
//
// r6.1: LOWFREQ guard (clock-ovh proxy — power API Intel Speed Shift'te
//   yaniltici: oran=1.00 donerken makine 3x yavasti). r5: per-worker RTT.
//   r4: p99 govde kapisi + ovh=min + 3c throughput. r3: runtime round-trip.
//   r2: max kapisi kaldirildi (uc deger teorisi ~log(n) buyur; percentil +
//   asim ORANI orneklem buyuklugune karsi stabildir).
//
// Gürültülü makinede kapıları atlamak için: OCTULIP_WCET_SKIP_GATES=1
// ============================================================================

#include <gtest/gtest.h>

#include "../c_api/octulip_c_api.h"
#include "../core/cellular_allocator.hpp"
#include "../c_api/octulip_ai.h"
#include "../storage/duckdb_telemetry_bridge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <powrprof.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#if defined(_MSC_VER)
#include <avrt.h>
#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "powrprof.lib")
#endif
#else
#include <sched.h>
#endif

#if defined(_M_X64) || defined(__x86_64__)
#define OCTULIP_TICK_SRC 1
#elif defined(__aarch64__) && !defined(_MSC_VER)
#define OCTULIP_TICK_SRC 2
#else
#define OCTULIP_TICK_SRC 0
#endif

namespace octulip_wcet {

using Ticks = uint64_t;

// ---------------------------------------------------------------------------
// clock-ovh esigi (TSC tick). KANIT bantlari (40+ kosu):
//   nominal   : 46-110   (README kosulari burada olculdu)
//   ramp gecis: 120-180  (boost yetismiyor — warmup kismen yardimci)
//   kalici cap: 198-295+ (guc plani/DTT kilitli — warmup ISLEMEZ)
// NOT: ovh = rdtscp+lfence ciftinin TSC-tick maliyeti = cekirdek/TSC saat
// orani. TSC sabittir (0.306 ns/tick hic degismedi); frekans duserse aynı
// instruction daha cok tick alir -> ovh yukselir. Bu, power API'den
// guvenilir TEK proxy'dir (CurrentMhz Speed Shift'te nominal doner).
// ---------------------------------------------------------------------------
constexpr Ticks kLowFreqOvhTicks = 150;

inline Ticks tick() noexcept {
    #if OCTULIP_TICK_SRC == 1
    #if defined(_MSC_VER) && !defined(__clang__)
    unsigned aux;
    _mm_lfence();
    Ticks t = __rdtscp(&aux);
    _mm_lfence();
    return t;
    #else
    uint32_t lo, hi, aux;
    __asm__ volatile("lfence\n\trdtscp\n\tlfence"
        : "=a"(lo), "=d"(hi), "=c"(aux) : : "memory");
    return (static_cast<Ticks>(hi) << 32) | static_cast<Ticks>(lo);
    #endif
    #elif OCTULIP_TICK_SRC == 2
    Ticks v;
    asm volatile("mrs %0, cntvct_el0" : "=r"(v) : : "memory");
    return v;
    #else
    return static_cast<Ticks>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    #endif
}

// ---------------------------------------------------------------------------
// Anti-elision bariyerleri: derleyicinin olculen isi silmesini engeller.
// Header-only template'ler icin KRITIK (allocate() inline edilip silinebilirdi
// — eski "Min: 0 ns" artefaktinin sebebi buydu).
// ---------------------------------------------------------------------------
template <class T>
inline void do_not_optimize(T const& v) noexcept {
    #if defined(_MSC_VER) && !defined(__clang__)
    (void)v;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    #else
    asm volatile("" : : "g"(v) : "memory");
        #endif
        }
inline void clobber() noexcept {
    #if defined(_MSC_VER) && !defined(__clang__)
    std::atomic_signal_fence(std::memory_order_seq_cst);
    #else
    asm volatile("" : : : "memory");
        #endif
        }

// tick -> ns kalibrasyonu. TSC-nano sanirse (SRC=0) sayilara guvenme.
inline double ns_per_tick(unsigned calib_ms = 120) {
    #if OCTULIP_TICK_SRC == 0
    (void)calib_ms;
    return 1.0;
    #else
    namespace ch = std::chrono;
    const Ticks c0 = tick();
    const auto  t0 = ch::steady_clock::now();
    std::this_thread::sleep_for(ch::milliseconds(calib_ms));
    const Ticks c1 = tick();
    const auto  t1 = ch::steady_clock::now();
    return (ch::duration<double>(t1 - t0).count() * 1e9) /
        static_cast<double>(c1 - c0);
    #endif
}

// ---------------------------------------------------------------------------
// cpu_pause — SIRA DÜZELTMESİ (r6.2): boost_warmup'tan ONCE tanımlanmalıdır
// (C++ tek geçişli isim araması; 'undeclared identifier' hatasının kökü).
inline void cpu_pause() noexcept {
    #if defined(_MSC_VER) && !defined(__clang__)
    _mm_pause();
    #elif defined(__x86_64__) || defined(_M_X64)
    __builtin_ia32_pause();
    #elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
        #else
        std::this_thread::yield();
        #endif
    }

    // r6.2: BOOST WARMUP — pinli cekirdegi boost durumuna getirir (150ms
    // wall-clock spin; pause maliyeti mimariye gore degisir, bu yuzden sure
    // duvar saatine baglanir, iterasyona degil).
    // NOT: kalici cap'te (guc plani kilitli) warmup islemez — o durum LOWFREQ
    // guard'in isi (x3 gevsemis kapilarla anlamli kosu).
    inline void boost_warmup(unsigned ms = 150) noexcept {
        const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < deadline) {
            cpu_pause();
        }
    }

    // r6.1: SADECE raporlama — CurrentMhz/MaxMhz Intel Speed Shift'te gercek
    // cekirdek saatini vermez (oran=1.00 donerken makine 3x yavasti). Fingerprint
    // ham dataya girer, TEŞHİS clock-ovh ile yapilir.
    inline double cpu_freq_ratio_report() noexcept {
        #if defined(_WIN32)
        struct PROCESSOR_POWER_INFORMATION {
            ULONG Number;
            ULONG MaxMhz;
            ULONG CurrentMhz;
            ULONG MhzLimit;
            ULONG MaxIdleState;
            ULONG CurrentIdleState;
        };
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        if (si.dwNumberOfProcessors == 0) return 1.0;

        std::vector<uint8_t> buf(
            static_cast<size_t>(si.dwNumberOfProcessors) * sizeof(PROCESSOR_POWER_INFORMATION));
        if (CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                                   buf.data(), static_cast<ULONG>(buf.size())) != 0) {
            return 1.0;
        }
        const auto* p = reinterpret_cast<const PROCESSOR_POWER_INFORMATION*>(buf.data());
        ULONG max_mhz = 0, cur_mhz = 0;
        for (DWORD i = 0; i < si.dwNumberOfProcessors; ++i) {
            if (p[i].MaxMhz     > max_mhz) max_mhz = p[i].MaxMhz;
            if (p[i].CurrentMhz > cur_mhz) cur_mhz = p[i].CurrentMhz;
        }
        if (max_mhz == 0) return 1.0;
        return static_cast<double>(cur_mhz) / static_cast<double>(max_mhz);
        #else
        return 1.0;
        #endif
    }

    // ---------------------------------------------------------------------------
    // RtSession — olcum oturumu: pin + TIME_CRITICAL + HIGH_PRIORITY_CLASS +
    // PowerRequest + MMCSS. RAII: test bitince eski duruma doner.
    // preferred_core: worker i -> core i pinlendigi icin main, worker alaninin
    // DISINA (core kWorkers) gider — worker'la fiziksel cekirdek paylasmaz.
    // ---------------------------------------------------------------------------
    class RtSession {
        public:
        explicit RtSession(unsigned preferred_core = UINT32_MAX) noexcept {
            #if defined(_WIN32)
            prev_class_ = GetPriorityClass(GetCurrentProcess());
            SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
            #if defined(_MSC_VER)
            REASON_CONTEXT rc{};
            rc.Version = POWER_REQUEST_CONTEXT_VERSION;
            rc.Flags   = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
            rc.Reason.SimpleReasonString = L"Octulip WCET benchmark";
            power_ = PowerCreateRequest(&rc);
            if (power_) PowerSetRequest(power_, PowerRequestHighPerformance);
            #endif
            DWORD_PTR pmask = 0, smask = 0;
            if (GetProcessAffinityMask(GetCurrentProcess(), &pmask, &smask) && pmask) {
                DWORD_PTR pick = 0;
                if (preferred_core != UINT32_MAX && preferred_core < 63 &&
                    (pmask & (1ull << preferred_core))) {
                    pick = 1ull << preferred_core;
                } else {
                    for (int b = 1; b < 63; ++b)
                        if (pmask & (1ull << b)) { pick = 1ull << b; break; }
                    if (!pick) pick = pmask & (~pmask + 1);
                }
                prev_mask_ = SetThreadAffinityMask(GetCurrentThread(), pick);
            }
            prev_prio_ = GetThreadPriority(GetCurrentThread());
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
            #if defined(_MSC_VER)
            DWORD idx = 0;
            mmcss_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &idx);
            if (mmcss_) AvSetMmThreadPriority(mmcss_, AVRT_PRIORITY_CRITICAL);
            #endif
            #elif defined(__linux__)
            const unsigned hc   = std::thread::hardware_concurrency();
            const unsigned core = (preferred_core != UINT32_MAX)
            ? preferred_core : (hc > 1 ? 1u : 0u);
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(core, &set);
            sched_setaffinity(0, sizeof(set), &set);
            sched_param sp{};
            sp.sched_priority = sched_get_priority_max(SCHED_FIFO);
            sched_setscheduler(0, SCHED_FIFO, &sp);
            #endif
        }
        ~RtSession() {
            #if defined(_WIN32)
            if (prev_mask_) SetThreadAffinityMask(GetCurrentThread(), prev_mask_);
            SetThreadPriority(GetCurrentThread(), prev_prio_);
            SetPriorityClass(GetCurrentProcess(), prev_class_);
            #if defined(_MSC_VER)
            if (mmcss_) AvRevertMmThreadCharacteristics(mmcss_);
            if (power_) { PowerClearRequest(power_, PowerRequestHighPerformance); CloseHandle(power_); }
            #endif
            #endif
        }
        RtSession(const RtSession&) = delete;
        RtSession& operator=(const RtSession&) = delete;
        private:
        #if defined(_WIN32)
        DWORD     prev_class_ = 0;
        DWORD_PTR prev_mask_  = 0;
        int       prev_prio_  = THREAD_PRIORITY_NORMAL;
        #if defined(_MSC_VER)
        HANDLE    mmcss_ = nullptr;
        HANDLE    power_ = nullptr;
        #endif
        #endif
    };

    // ---------------------------------------------------------------------------
    // Samples — sabit kapasiteli ornek toplama (olcum dongusunda heap YOK).
    // NOT: "net" kolonu = ham - ovh. Kapili kosularda clock-ovh tasimasi yuzunden
    // negatif cikabilir (olcum atletinin kendisi aletin sinirinda); o zaman ham
    // degere bak. Uc deger teorisine karsi max yerine percentil + oran kullan.
    // ---------------------------------------------------------------------------
    class Samples {
        public:
        explicit Samples(size_t capacity) { d_.reserve(capacity); }
        inline void add(Ticks t) { d_.push_back(t); }

        struct Summary {
            double min = 0, p50 = 0, p90 = 0, p99 = 0, p999 = 0, p9999 = 0, max = 0, mean = 0;
            size_t n = 0;
        };

        Summary summarize() {
            std::sort(d_.begin(), d_.end());
            Summary s{};
            s.n = d_.size();
            if (s.n == 0) return s;
            s.min = static_cast<double>(d_.front());
            const auto at = [&](double p) -> double {
                return static_cast<double>(d_[static_cast<size_t>(
                    p * static_cast<double>(s.n - 1))]);
            };
            s.p50 = at(0.50); s.p90 = at(0.90); s.p99 = at(0.99);
            s.p999 = at(0.999); s.p9999 = at(0.9999);
            s.max = static_cast<double>(d_.back());
            Ticks acc = 0;
            for (const Ticks t : d_) acc += t;
            s.mean = static_cast<double>(acc) / static_cast<double>(s.n);
            return s;
        }

        // summarize() SONRASI gecerli:
        size_t count_above(Ticks t) const {
            return d_.size() - static_cast<size_t>(
                std::upper_bound(d_.begin(), d_.end(), t) - d_.begin());
        }
        std::vector<Ticks> top(size_t k) const {   // outlier teshisi
            k = std::min(k, d_.size());
            return std::vector<Ticks>(d_.end() - static_cast<std::ptrdiff_t>(k), d_.end());
        }
        private:
        std::vector<Ticks> d_;
    };

    inline void print_report(const char* name, const Samples& samples,
                             const Samples::Summary& s, double npt,
                             Ticks clock_ovh_ticks, double budget_ns) {
        const auto ns = [&](double t) { return t * npt; };
        std::printf("\n[WCET] %s  (n=%zu, %.3f ns/tick, clock-ovh=%.0f tick ~= %.1f ns)\n",
                    name, s.n, npt,
                    static_cast<double>(clock_ovh_ticks),
                    ns(static_cast<double>(clock_ovh_ticks)));
        const auto row = [&](const char* label, double t) {
            std::printf("  %-7s: %9.1f ns   (net ~%9.1f ns)\n",
                        label, ns(t), ns(t - static_cast<double>(clock_ovh_ticks)));
        };
        row("min", s.min);
        row("p50", s.p50);   row("p90", s.p90);  row("p99", s.p99);
        row("p99.9", s.p999); row("p99.99", s.p9999);
        row("max", s.max);   row("mean", s.mean);

        const Ticks  budget_ticks = static_cast<Ticks>(budget_ns / npt);
        const size_t over = samples.count_above(budget_ticks);
        std::printf("  budget : >%.0f ns olan ornek: %zu / %zu (%.4f%%)\n",
                    budget_ns, over, s.n,
                    100.0 * static_cast<double>(over) / static_cast<double>(s.n));

        std::printf("  top-8  : ");
        for (const Ticks t : samples.top(8))
            std::printf("%.0f ", ns(static_cast<double>(t)));
        std::printf("(ns) <- outlier teshisi\n");
    }

    // ---------------------------------------------------------------------------
    // GateConfig — 4 katmanli kapi (max kapigi YOK — uc deger teorisi ~log(n):
    // buyuk kosularda max kapisi giderek flakier olur; percentil + oran stabil):
    //   p99   : stabil govde kapisi  (0 = kapali)
    //   tail  : p99.99               (0 = rapor-only; oynak wakeup bantlari icin)
    //   noise : OS gurultu butcesi   (%orani — tek DPC blip'ini tolere eder)
    //   stall : katastrofik tavan    (hot-path'e giren I/O/lock/malloc yakalanir)
    // ---------------------------------------------------------------------------
    struct GateConfig {
        double p99_ns;
        double tail_ns;
        double outlier_ns;
        double noise_frac;
        double stall_ns;
        int    max_stalls;
    };

    inline void apply_gates(bool enabled, const char* name, const Samples& s,
                            const Samples::Summary& sum, double npt,
                            const GateConfig& g) {
        if (!enabled) return;

        if (g.p99_ns > 0) {
            const double p99_ns = sum.p99 * npt;
            EXPECT_LT(p99_ns, g.p99_ns)
                << name << ": p99 (" << p99_ns << " ns) butceyi asti.";
        }
        if (g.tail_ns > 0) {
            const double p9999_ns = sum.p9999 * npt;
            EXPECT_LT(p9999_ns, g.tail_ns)
                << name << ": p99.99 (" << p9999_ns << " ns) tail butcesini asti.";
        }

        const size_t noise = s.count_above(static_cast<Ticks>(g.outlier_ns / npt));
        const double frac  = static_cast<double>(noise) / static_cast<double>(sum.n);
        EXPECT_LE(frac, g.noise_frac)
            << name << ": >" << g.outlier_ns << " ns gurultu orani %" << (frac * 100.0)
            << " (izin: %" << (g.noise_frac * 100.0) << ")";

        const size_t stalls = s.count_above(static_cast<Ticks>(g.stall_ns / npt));
        EXPECT_LE(static_cast<int>(stalls), g.max_stalls)
            << name << ": " << stalls << " ornek " << g.stall_ns << " ns uzeri (katastrofik).";

        std::printf("  gates  : p99=%.1f/%.0f ns | p99.99=%.1f%s | noise=%.4f%%/%.2f%% | stalls=%d/<=%d\n",
                    sum.p99 * npt, g.p99_ns, sum.p9999 * npt,
                    g.tail_ns > 0 ? "" : " (rapor)",
                    frac * 100.0, g.noise_frac * 100.0,
                    static_cast<int>(stalls), g.max_stalls);
    }

    // ---------------------------------------------------------------------------
    inline void spin_until(const std::atomic<uint64_t>& c, uint64_t target) noexcept {
        while (c.load(std::memory_order_acquire) < target) cpu_pause();
    }

    // Pad 64B — komsu slotlara ayni cache line'dan yazma (false-sharing) olmasin.
    // t_enqueue: producer yazar | t_execute: worker yazar. Producer, done sayacini
    // acquire ile gorerek t_execute okuma hakkini kazanir (release/acquire zinciri).
    struct alignas(64) RttSlot {
        std::atomic<uint64_t>* done;
    uint64_t t_enqueue;
    uint64_t t_execute;
    uint32_t worker_id;
    uint32_t pad;
};

// Capraz-core rdtscp: invariant TSC cekirdekler arasi senkrondur (2008+ x86).
inline void rtt_task(void* arg, uint32_t worker_id) noexcept {
    auto* s = static_cast<RttSlot*>(arg);
    s->t_execute = tick();
    s->worker_id = worker_id;
    s->done->fetch_add(1, std::memory_order_release);
}

// RAII runtime: ASSERT erken donse bile stop/destroy garantili.
class RuntimeGuard {
    public:
    RuntimeGuard(uint32_t workers, bool pin)
    : h_(octulip_runtime_create(workers, pin)) {
        if (h_) octulip_runtime_start(h_);
    }
    ~RuntimeGuard() {
        if (h_) { octulip_runtime_stop(h_); octulip_runtime_destroy(h_); }
    }
    operator OctulipRuntimeHandle() const noexcept { return h_; }
    RuntimeGuard(const RuntimeGuard&)            = delete;
    RuntimeGuard& operator=(const RuntimeGuard&) = delete;
    private:
    OctulipRuntimeHandle h_;
};

} // namespace octulip_wcet

// ============================================================================
TEST(WCETTest, DeterministicLatency) {
using namespace octulip_wcet;

const char*  skip          = std::getenv("OCTULIP_WCET_SKIP_GATES");
const bool   gates_enabled = !(skip && skip[0] == '1');

const unsigned hc = std::thread::hardware_concurrency();
const uint32_t kWorkers =
static_cast<uint32_t>(hc > 8 ? 8 : (hc > 1 ? hc - 1 : 1));

const RtSession rt_session(kWorkers);

// ---- r6.3: BOOST WARMUP (300ms) — ramp false-positive'ini tam kapat -----
// 150ms yeterli olmuyordu: kimi koşularda ovh hâlâ 220 tick ölçülüp
// LOWFREQ işaretleniyordu (sayılar nominaldi). 300ms rampayı kapatır;
// gerçek cap'te (güç planı kilitli) zaten işe yaraması GEREKMEZ —
// o durum guard'ın doğru tetiklendiği senaryodur.
boost_warmup(300);

const double npt = ns_per_tick();
ASSERT_GT(npt, 0.0);

// clock-ovh olcumu (r6.2: warmup SONRASI). min alinir — kirli orneklerle
// p50 kullanilinca "net" kolonu negatif tasiyordu (r4 fix'i).
Samples ovh(4096);
for (int i = 0; i < 4096; ++i) {
    const Ticks t0 = tick();
    const Ticks t1 = tick();
    ovh.add(t1 - t0);
}
const Ticks ovh_ticks = static_cast<Ticks>(ovh.summarize().min);

// ---- FREKANS GUARD (r6.2: warmup'li ovh) ---------------------------------
const double power_ratio = cpu_freq_ratio_report();
const bool   lowfreq     = (ovh_ticks > kLowFreqOvhTicks);
const double gate_scale  = lowfreq ? 3.0 : 1.0;

std::printf("\n=== Octulip WCET v1.9.0-r6.3 | gates=%s | %.3f ns/tick | workers=%u ===\n",
            gates_enabled ? "ON" : "SKIP", npt, kWorkers);
std::printf("=== clock-ovh=%llu tick (esik %llu, warmup 300ms) | power-ratio=%.2f%s ===\n",
            static_cast<unsigned long long>(ovh_ticks),
            static_cast<unsigned long long>(kLowFreqOvhTicks),
            power_ratio,
            lowfreq ? "  [LOWFREQ] kapilar x3 gevsetildi (sayilar README'ye yazilmaz)" : "");

// ===========================================================================
// KAPI KALIBRASYONU — her kapinin KANIT kaydi (kural: olc -> marj koy):
//
// kGate          : allocator clear'li p99=66-76ns (5 koşu) -> 120ns (1.6x)
//                  codec p99=50.2-51.5ns (altin kosu 50.6) -> ayni kapida
//                  rahat; ikisi bellek/ALU resident benzer profiller.
// kGateClear     : clear'suz p99=30.0-31.6ns (3 koşu) -> 80ns (2.5x)
// kRttGate       : idle RTT p99=701-838ns (7+ koşu) -> 5000ns (~6x;
//                  wakeup mekanizmasi perturbasyona en acik yol — genis marj
//                  bilincli, govdeyi degil kuyrugu korur)
// kGateBandit    : bandit choose p99=146.5ns (ilk olcum, nominal) ->
//                  200ns (1.36x). Matematiksel taban: 8x16 mul + 8 sqrt;
//                  daha dusuk kapı kodu degil GPU/dongu degisimini bekler.
// ===========================================================================
constexpr GateConfig kGateNominal      {120.0, 0.0, 1'000.0, 0.0005, 100'000.0, 2};
constexpr GateConfig kGateClearNominal { 80.0, 0.0,   500.0, 0.0005,  50'000.0, 2};
constexpr GateConfig kRttGateNominal   {5'000.0, 0.0, 100'000.0, 0.005, 1'000'000.0, 2};
constexpr GateConfig kGateBanditNominal{  200.0, 0.0,  2'000.0, 0.0005, 100'000.0, 2};

const GateConfig kGate{
    kGateNominal.p99_ns     * gate_scale, kGateNominal.tail_ns     * gate_scale,
    kGateNominal.outlier_ns * gate_scale, kGateNominal.noise_frac,
    kGateNominal.stall_ns   * gate_scale, kGateNominal.max_stalls};
const GateConfig kGateClear{
    kGateClearNominal.p99_ns     * gate_scale, kGateClearNominal.tail_ns     * gate_scale,
    kGateClearNominal.outlier_ns * gate_scale, kGateClearNominal.noise_frac,
    kGateClearNominal.stall_ns   * gate_scale, kGateClearNominal.max_stalls};
const GateConfig kRttGate{
    kRttGateNominal.p99_ns     * gate_scale, kRttGateNominal.tail_ns     * gate_scale,
    kRttGateNominal.outlier_ns * gate_scale, kRttGateNominal.noise_frac,
    kRttGateNominal.stall_ns   * gate_scale, kRttGateNominal.max_stalls};
const GateConfig kGateBandit{
    kGateBanditNominal.p99_ns     * gate_scale, kGateBanditNominal.tail_ns     * gate_scale,
    kGateBanditNominal.outlier_ns * gate_scale, kGateBanditNominal.noise_frac,
    kGateBanditNominal.stall_ns   * gate_scale, kGateBanditNominal.max_stalls};

// ===========================================================================
// 1. Ping-Pong Allocator (clear'lu) — VARSAYILAN sozlesme.
//    Not: clear'lu swap, eski OKUNAN bankayi flip'ten once sifirlar —
//    coklu tuketici senaryosunda tek guvenli mod (sozlesme cellular_
//    allocator.hpp basinda). 4096B memset bu sayinin ~%60'idir
//    (clear'suz ile farki birebir memset cevrim maliyeti — r6.2'de
//    model dogrulandi).
// ===========================================================================
{
    octulip::core::CellularAllocator<4096> alloc;
    for (int i = 0; i < 20'000; ++i) {
    void* p = alloc.allocate(64);
    do_not_optimize(p);
    alloc.swap_banks();
}
clobber();

constexpr int    kIters    = 100'000;
constexpr double kBudgetNs = 500.0; // bilgilendirici satir icin

Samples samples(kIters);
for (int i = 0; i < kIters; ++i) {
const Ticks t0 = tick();
void* p = alloc.allocate(64);
do_not_optimize(p);
alloc.swap_banks();
const Ticks t1 = tick();
samples.add(t1 - t0);
}

const auto sum = samples.summarize();
print_report("Ping-Pong Allocator (clear'lu)", samples, sum, npt, ovh_ticks, kBudgetNs);
apply_gates(gates_enabled, "Ping-Pong Allocator (clear'lu)", samples, sum, npt, kGate);
}

// ===========================================================================
// 1b. Ping-Pong Allocator (clear'suz) — v1.9.0 README sayisi.
//    Tek-tuketici over-write senaryosu: uretici yazdigi bankaya doneceginde
//    icerik uzerine yazilir, sifira ihtiyac yok. ALTIN KAYIT (nominal):
//    p50=29.7 / p99=31.3 / p99.99=35.8ns — %99.99'luk ornek 8ns bandinda.
// ===========================================================================
{
    octulip::core::CellularAllocator<4096> alloc;
    for (int i = 0; i < 20'000; ++i) {
    void* p = alloc.allocate(64);
    do_not_optimize(p);
    alloc.swap_banks(false);
}
clobber();

constexpr int    kIters    = 100'000;
constexpr double kBudgetNs = 200.0;

Samples samples(kIters);
for (int i = 0; i < kIters; ++i) {
const Ticks t0 = tick();
void* p = alloc.allocate(64);
do_not_optimize(p);
alloc.swap_banks(false);
const Ticks t1 = tick();
samples.add(t1 - t0);
}

const auto sum = samples.summarize();
print_report("Ping-Pong Allocator (clear'suz)", samples, sum, npt, ovh_ticks, kBudgetNs);
apply_gates(gates_enabled, "Ping-Pong Allocator (clear'suz)", samples, sum, npt, kGateClear);
}

// ===========================================================================
// 2. HardenedCodec (AES-NI keystream maske) — hot-path maskeleme katmani.
//    DURUSTLUK NOTU: tek AESENC round + salt-XOR; TAM AES-CTR/GCM DEGIL
//    (bilincli tasarim — WCET determinizmi onceligi; README'de "maskeleme"
//    adiyla yazar, "sifreleme" olarak satilmaz). ALTIN KAYIT: p99.9=50.9,
//    p99.99=50.9ns — 100k ornekte son binde-dokuz ayni degerde.
// ===========================================================================
{
ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
OctulipPacket pkt{};
pkt.id = 1;

for (int i = 0; i < 20'000; ++i) {
octulip_encrypt_packet(&pkt, 0xAAAAAAAABBBBBBBB, 0xCCCCCCCCDDDDDDDD);
do_not_optimize(pkt.id);
}
clobber();

constexpr int    kIters    = 100'000;
constexpr double kBudgetNs = 1000.0;

Samples samples(kIters);
for (int i = 0; i < kIters; ++i) {
const Ticks t0 = tick();
octulip_encrypt_packet(&pkt, 0xAAAAAAAABBBBBBBB, 0xCCCCCCCCDDDDDDDD);
const Ticks t1 = tick();
do_not_optimize(pkt.id);
samples.add(t1 - t0);
}

const auto sum = samples.summarize();
print_report("HardenedCodec (AES-NI maske)", samples, sum, npt, ovh_ticks, kBudgetNs);
apply_gates(gates_enabled, "HardenedCodec (AES-NI maske)", samples, sum, npt, kGate);
}

// ===========================================================================
// 3a. Idle Round-Trip — submit->execute tekil gecikme (bos sistem).
//    ALTIN KAYIT: p50=428.6 / p99=748.2 / p99.99=918.8ns (tarihsel
//    p99.99 8-17us bandindan onlarca kat daha sik — HIGHEST oncelik +
//    grace fazinin birikimli kazanci). Kapinin 6x genis olmasi bilincli:
//    wakeup yolu perturbasyona en acik; govdeyi degil kuyrugu korur.
//    NOT: tick() capraz-core okur (worker tarafinda); invariant TSC
//    senkron varsayimi gecerli. "net" kolonunu burada yorumlama —
//    icinde iki lfence + submit yolu var.
// ===========================================================================
{
constexpr uint32_t kWarmup = 200;
constexpr uint32_t kRounds = 2'000;

RuntimeGuard runtime(kWorkers, /*pin*/ true);
ASSERT_NE(static_cast<OctulipRuntimeHandle>(runtime), nullptr);

std::atomic<uint64_t> done{0};
RttSlot slot{};
slot.done = &done;

for (uint32_t i = 0; i < kWarmup; ++i) {
octulip_runtime_submit(runtime, rtt_task, &slot, kWorkers);
spin_until(done, i + 1);
}

// r5: per-worker kirilim (hibrit topoloji tani araci)
std::vector<std::vector<Ticks>> per_worker(kWorkers);

Samples samples(kRounds);
for (uint32_t i = 0; i < kRounds; ++i) {
const Ticks t0 = tick();
octulip_runtime_submit(runtime, rtt_task, &slot, kWorkers);
spin_until(done, kWarmup + i + 1);
const Ticks rtt = slot.t_execute - t0;
samples.add(rtt);
per_worker[slot.worker_id].push_back(rtt);
}

const auto sum = samples.summarize();
print_report("Runtime Idle RTT", samples, sum, npt, ovh_ticks, 5'000.0 * gate_scale);
apply_gates(gates_enabled, "Runtime Idle RTT", samples, sum, npt, kRttGate);

// YORUM KILAVUZU (255U): w0/w1 = P-ada (~350-420ns), w2-w7 = E-ada
// (~410-510ns). Bir P cifti digerinden belirgin yavassa -> frekans/
// arka plan baskisi. Tum E-worker'lar benzer ve P'den yavassa -> ada
// etkisi (olculen ~%25).
std::printf("  per-worker (w -> mantiksal core w):\n");
for (uint32_t w = 0; w < kWorkers; ++w) {
auto& v = per_worker[w];
if (v.empty()) {
    std::printf("    w%u -> core %2u : n=0  (hic gorev alamadi!)\n", w, w);
    continue;
}
std::sort(v.begin(), v.end());
const double p50 = static_cast<double>(v[v.size() / 2]) * npt;
const size_t i99 = (v.size() - 1) * 99 / 100;
const double p99 = static_cast<double>(v[i99]) * npt;
const double pmax = static_cast<double>(v.back()) * npt;
std::printf("    w%u -> core %2u : n=%4zu  p50=%7.0f  p99=%8.0f  max=%9.0f ns\n",
            w, w, v.size(), p50, p99, pmax);
}
}

// ===========================================================================
// 3b. Burst RTT (kuyruk dahil) — RAPOR amacli, KAPISIZ.
//    Kuyruk gecikmesi tasarim geregi yuk ile buyur (queueing teorisi);
//    determinizm kapisi 3a'dadir. Burasi throughput + dagilim raporu.
//    EXPECT_EQ bilerek KESIN: duplikasyon = double-exec bug'i (ChaseLev
//    fantom-bottom fix'inin kalici dogrulama kapisi).
// ===========================================================================
{
constexpr uint32_t kTasks = 20'000;

RuntimeGuard runtime(kWorkers, true);
ASSERT_NE(static_cast<OctulipRuntimeHandle>(runtime), nullptr);

std::atomic<uint64_t> done{0};
std::vector<RttSlot> slots(kTasks);
for (auto& s : slots) s.done = &done;

const Ticks t_wall0 = tick();
for (uint32_t i = 0; i < kTasks; ++i) {
     slots[i].t_enqueue = tick();
     octulip_runtime_submit(runtime, rtt_task, &slots[i], kWorkers);
     }
     spin_until(done, kTasks);
     const Ticks t_wall1 = tick();

EXPECT_EQ(done.load(), static_cast<uint64_t>(kTasks))
<< "\n!!! GOREV DUPLIKASYONU: submitted=" << kTasks
<< ", executed=" << done.load()
<< " -> ChaseLevDeque pop/steal cift-tahsis yarisi.";

const double wall_ns = static_cast<double>(t_wall1 - t_wall0) * npt;
std::printf("\n[WCET] Burst Throughput: %u gorev / %.3f ms = %.2f M gorev/sn\n",
            kTasks, wall_ns / 1e6,
            static_cast<double>(kTasks) / wall_ns * 1e3);

Samples samples(kTasks);
for (uint32_t i = 0; i < kTasks; ++i)
samples.add(slots[i].t_execute - slots[i].t_enqueue);
const auto sum = samples.summarize();
print_report("Runtime Burst RTT (kuyruk dahil)", samples, sum, npt, ovh_ticks, 10'000.0 * gate_scale);
}

// ===========================================================================
// 3c. Engine Throughput — ENSTRUMANTASYONSUZ tavan.
//    Her gorev kendi (padded) sayacina relaxed increment yazar; capraz-core
//    rdtscp ve tek-atomic contention YOK -> motorun gercek tavanini olcer.
//    Ayrica 1M gorevlik BUYUK ORNEKLEM: duplikasyon stress dogrulamasi.
//    ALTIN KAYIT: 10.01M gorev/sn (99.9ms); dagilim +/-3% (ada farki dahil).
// ===========================================================================
{
    constexpr uint32_t kTasks = 1'000'000;
    RuntimeGuard runtime(kWorkers, true);
    ASSERT_NE(static_cast<OctulipRuntimeHandle>(runtime), nullptr);

    struct alignas(64) WorkerCounter { std::atomic<uint64_t> v{0}; };
    std::vector<WorkerCounter> wc(kWorkers);

    auto empty_task = [](void* arg, uint32_t worker_id) noexcept {
        auto* c = static_cast<WorkerCounter*>(arg);
        c[worker_id].v.fetch_add(1, std::memory_order_relaxed);
    };

    const Ticks t_wall0 = tick();
    for (uint32_t i = 0; i < kTasks; ++i) {
        octulip_runtime_submit(runtime, empty_task, wc.data(), kWorkers);
    }

    // Guvenlik siniri: 10 sn sonra pes et (takiliyorsa raporla, askida kalma).
    const Ticks kDeadlineTicks = static_cast<Ticks>(1e10 / npt);
    uint64_t total = 0;
    do {
        cpu_pause();
        total = 0;
        for (const auto& c : wc)
             total += c.v.load(std::memory_order_acquire);
    } while (total < kTasks && (tick() - t_wall0) < kDeadlineTicks);
    const Ticks t_wall1 = tick();

    const double wall_ns = static_cast<double>(t_wall1 - t_wall0) * npt;
    std::printf("\n[WCET] Engine Throughput: %u gorev / %.3f ms = %.2f M gorev/sn (enstrumantasyonsuz)\n",
                kTasks, wall_ns / 1e6,
                static_cast<double>(kTasks) / wall_ns * 1e3);

    std::printf("  worker dagilimi: ");
    uint64_t dup_check = 0;
    for (const auto& c : wc) {
    const uint64_t v = c.v.load(std::memory_order_relaxed);
    dup_check += v;
    std::printf("%llu ", static_cast<unsigned long long>(v));
}
std::printf("\n");

EXPECT_EQ(total, static_cast<uint64_t>(kTasks))
<< "3c: 10 sn icinde " << total << "/" << kTasks
<< " gorev tamamlandi (deadlock veya kayip gorev).";
EXPECT_EQ(dup_check, static_cast<uint64_t>(kTasks))
<< "3c: 1M gorevde duplikasyon tespit edildi (executed=" << dup_check
<< "). ChaseLev fix dogrulamasi BASARISIZ.";
}

// ===========================================================================
// 4. AI Bandit choose WCET (v1.9.0) — AI yolunun determinizm sözlesmesine
//    girdigi yer. Senaryo: 8 kol (savunma rotasi), 16-boyutlu baglam
//    (tehdit imzasi). Hot-path sozlesmesi: heap'siz, O(k*d) sabit zaman,
//    deterministik (ayni seed -> ayni kararlar; test_bandit sigortalari).
//    ILK OLCUM (nominal, ovh=83): p50=138.8 / p99=146.5ns. Matematiksel
//    taban: 8x16 mul-add + 8 sqrt — bu bant kod sismanligindan degil,
//    isin kendisinden gelir.
// ===========================================================================
{
ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
OctulipBanditHandle bandit = octulip_ai_bandit_create(8, 16, 2.0, 0xA1C7ULL);
ASSERT_NE(bandit, nullptr);

std::vector<float> ctx(16);
for (int i = 0; i < 16; ++i) ctx[i] = 0.1f + 0.05f * (i % 7);

for (int i = 0; i < 20'000; ++i) {
const int32_t a = octulip_ai_bandit_choose(bandit, ctx.data());
do_not_optimize(a);
}
clobber();

constexpr int    kIters    = 100'000;
constexpr double kBudgetNs = 500.0;

Samples samples(kIters);
for (int i = 0; i < kIters; ++i) {
const Ticks t0 = tick();
const int32_t a = octulip_ai_bandit_choose(bandit, ctx.data());
const Ticks t1 = tick();
do_not_optimize(a);
samples.add(t1 - t0);
}

const auto sum = samples.summarize();
print_report("AI Bandit choose (k=8, d=16)", samples, sum, npt, ovh_ticks, kBudgetNs);
// r6.3 KALIBRASYON: kGate (120ns) degil, kGateBandit (200ns) —
// olculen dagilimdan turetilmis ozel kapisi. Sayiyi bukmak yerine
// kapisini koymak: sprintin disiplini bu.
apply_gates(gates_enabled, "AI Bandit choose (k=8, d=16)", samples, sum, npt, kGateBandit);
        octulip_ai_bandit_destroy(bandit);
    }

    // ===========================================================================
    // 5. DuckDB Async Telemetry push_sample() WCET (v1.9.x)
    //    Hot path, Cold DuckDB I/O thread arka planda appender ile yazarken
    //    64B TelemetrySample itmenin maliyetini olcer (sifir bloklama kaniti).
    // ===========================================================================
    {
        octulip::storage::DuckDBBridgeConfig db_cfg{};
        db_cfg.db_path = ":memory:";
        db_cfg.memory_limit = "128MB";
        db_cfg.duckdb_threads = 1;
        db_cfg.ring_capacity = 65536;

        octulip::storage::DuckDBTelemetryBridge bridge(db_cfg);
        ASSERT_TRUE(bridge.start());

        octulip::storage::TelemetrySample sample{};
        sample.timestamp_ns = 123456789ULL;
        sample.tasks_executed = 10000;
        sample.supervisor_active_bytes = 262144;
        sample.supervisor_capacity_bytes = 2097152;
        sample.bandit_arm = 1;
        sample.p99_latency_us = 0.85f;
        sample.bandit_reward = 0.99f;

        for (int i = 0; i < 10'000; ++i) {
            sample.timestamp_ns = static_cast<uint64_t>(i);
            bool ok = bridge.push_sample(sample);
            do_not_optimize(ok);
        }
        clobber();

        constexpr int    kIters    = 100'000;
        constexpr double kBudgetNs = 500.0;
        constexpr GateConfig kGateDuckNominal{250.0, 0.0, 2'000.0, 0.0005, 100'000.0, 2};
        const GateConfig kGateDuck{
            kGateDuckNominal.p99_ns     * gate_scale, kGateDuckNominal.tail_ns     * gate_scale,
            kGateDuckNominal.outlier_ns * gate_scale, kGateDuckNominal.noise_frac,
            kGateDuckNominal.stall_ns   * gate_scale, kGateDuckNominal.max_stalls};

        Samples samples(kIters);
        for (int i = 0; i < kIters; ++i) {
            sample.timestamp_ns = static_cast<uint64_t>(i);
            const Ticks t0 = tick();
            bool ok = bridge.push_sample(sample);
            const Ticks t1 = tick();
            do_not_optimize(ok);
            samples.add(t1 - t0);
        }

        const auto sum = samples.summarize();
        print_report("DuckDB Async Telemetry push_sample", samples, sum, npt, ovh_ticks, kBudgetNs);
        apply_gates(gates_enabled, "DuckDB Async Telemetry push_sample", samples, sum, npt, kGateDuck);
        std::printf("  duckdb : persisted=%llu | dropped=%llu\n",
                    static_cast<unsigned long long>(bridge.persisted_count()),
                    static_cast<unsigned long long>(bridge.dropped_count()));
        bridge.stop();
    }

    // ===========================================================================
    // r6.2: koşu-sonu ikinci ovh — ramp vs cap ayrımı.
    //   baslangic YUKSEK + son DUSUK = rampa (boost yetisti; LOWFREQ false-
    //   positive olurdu — artık raporda gorunur). Her ikisi YUKSEK = gercek
    //   cap (guc plani/DTT kilitli — warmup islemez, LOWFREQ dogru tetiklenir).
    //   ALTIN KOSU KANITI (r6.3): baslangic 83, son 87 — kusursuz stabil.
    // ===========================================================================
    {
        Samples ovh_end(1024);
        for (int i = 0; i < 1024; ++i) {
            const Ticks t0 = tick();
            const Ticks t1 = tick();
            ovh_end.add(t1 - t0);
        }
        const Ticks ovh_end_ticks = static_cast<Ticks>(ovh_end.summarize().min);
        // v1.9.1: ASCII-only — UTF-8 mojibake konsol bagimliligini kaldırır
        std::printf("\n=== end-of-run clock-ovh=%llu tick (start %llu)%s ===\n",
                    static_cast<unsigned long long>(ovh_end_ticks),
                    static_cast<unsigned long long>(ovh_ticks),
                    (ovh_ticks > kLowFreqOvhTicks && ovh_end_ticks <= kLowFreqOvhTicks)
                        ? "  -> RAMP detected (boost caught up)"
                        : "");
    }
}
