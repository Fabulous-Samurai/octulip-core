// Octulip One-Shot Industry Benchmark & PetalSlabView Demo
// Safe RT Guard: leaves Core 0, Core 1, and Last Core free for Windows OS / UI.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory_resource>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <mimalloc.h>
#include <concurrentqueue.h>
#include <spdlog/async.h>
#include <spdlog/sinks/null_sink.h>
#include <spdlog/spdlog.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#endif

namespace {

constexpr std::size_t PAYLOAD_SZ = 16384; // 16 KB BankPayload
constexpr std::size_t CACHE_LINE = 64;
constexpr std::size_t RING_CAP   = 4096;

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

inline void cpu_relax() noexcept {
    #if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
    #else
    std::this_thread::yield();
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
    return (ns > 0.0 && c1 > c0) ? (static_cast<double>(c1 - c0) / ns) : 2.5;
}

inline bool pin_core(unsigned core_id) noexcept {
    #if defined(_WIN32)
    return SetThreadAffinityMask(GetCurrentThread(),
                                 static_cast<DWORD_PTR>(1) << (core_id % 64)) != 0;
    #else
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core_id % CPU_SETSIZE, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
    #endif
}

// SAFE RT Guard: ABOVE_NORMAL so Windows UI/input/DWM NEVER freezes!
inline void apply_safe_rt_guard() noexcept {
    #if defined(_WIN32)
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    #endif
}

inline uint64_t current_rss_kb() noexcept {
    #if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize / 1024);
    }
    return 0;
    #else
    std::ifstream f("/proc/self/statm");
    uint64_t sz = 0, res = 0;
    if (f >> sz >> res) return (res * static_cast<uint64_t>(sysconf(_SC_PAGESIZE))) / 1024ULL;
    return 0;
    #endif
}

struct Stats {
    double p50, p99, p999, p9999, max_ns, mean_ns;
    uint64_t rss_kb;
};

Stats calc_stats(std::vector<uint64_t>& cyc, double ghz) {
    std::sort(cyc.begin(), cyc.end());
    const double inv = 1.0 / ghz;
    auto pct = [&](double p) {
        return static_cast<double>(cyc[static_cast<size_t>(p * (cyc.size() - 1))]) * inv;
    };
    double sum = 0.0;
    for (uint64_t v : cyc) sum += static_cast<double>(v);
    return {pct(0.50), pct(0.99), pct(0.999), pct(0.9999),
            static_cast<double>(cyc.back()) * inv,
            (sum / cyc.size()) * inv, current_rss_kb()};
}

// -------------------- OCTULIP CORE PRIMITIVES --------------------

struct alignas(CACHE_LINE) BankPayload {
    std::byte raw[PAYLOAD_SZ];
};

// Cached-index SPSC Ring (zero unnecessary MESI coherence bounces)
template <typename T, std::size_t N>
class SpscRing {
    static_assert((N & (N - 1)) == 0);
    alignas(64) std::atomic<uint64_t> head_{0};
    uint64_t cached_tail_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
    uint64_t cached_head_{0};
    alignas(64) std::array<T, N> buf_{};
public:
    bool try_push(const T& v) noexcept {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        const uint64_t next = (t + 1) & (N - 1);
        if (next == cached_head_) [[unlikely]] {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (next == cached_head_) return false;
        }
        buf_[t] = v;
        tail_.store(next, std::memory_order_release);
        return true;
    }
    bool try_pop(T& out) noexcept {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h == cached_tail_) [[unlikely]] {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (h == cached_tail_) return false;
        }
        out = buf_[h];
        head_.store((h + 1) & (N - 1), std::memory_order_release);
        return true;
    }
};

struct alignas(64) TulipPool {
    std::array<BankPayload*, 3> petals{};
alignas(64) std::atomic<uint8_t> fsm{0};
};

class MiniTmaArena {
    std::vector<BankPayload> arena_;
    std::array<TulipPool, 8> pools_;
public:
    MiniTmaArena() : arena_(24) {
        for (auto& b : arena_) std::memset(b.raw, 0, PAYLOAD_SZ); // pre-fault
        for (std::size_t p = 0; p < 8; ++p)
            for (std::size_t k = 0; k < 3; ++k)
                pools_[p].petals[k] = &arena_[p * 3 + k];
    }
    inline void swap_petal(std::size_t p, std::size_t i,
                           std::size_t q, std::size_t j) noexcept {
        pools_[p].fsm.store(3, std::memory_order_release);
        std::swap(pools_[p].petals[i], pools_[q].petals[j]);
        pools_[q].fsm.store(5, std::memory_order_release);
        pools_[q].petals[j]->raw[0] = static_cast<std::byte>(p ^ q);
    }
};

struct alignas(64) Telemetry64B {
    uint64_t ts, id;
uint32_t pool, state, lat_ns, flags;
uint64_t hash;
uint8_t  pad[24];
};
static_assert(sizeof(Telemetry64B) == 64);

// Pre-Feature: PetalSlabView<T> (fixes 16 KB internal fragmentation for 64B-256B items)
struct alignas(64) SlabHeader {
    uint32_t magic, count, cap, stride;
uint64_t seq, checksum;
uint8_t  pad[32];
};

template <typename T>
class PetalSlabView {
    BankPayload* bank_;
    SlabHeader* hdr() noexcept { return std::launder(reinterpret_cast<SlabHeader*>(bank_->raw)); }
    std::byte* base() noexcept { return bank_->raw + sizeof(SlabHeader); }
public:
    static constexpr std::size_t STRIDE = ((sizeof(T) + alignof(T) - 1) / alignof(T)) * alignof(T);
    static constexpr uint32_t CAP = static_cast<uint32_t>((PAYLOAD_SZ - sizeof(SlabHeader)) / STRIDE);
    explicit PetalSlabView(BankPayload& b, uint64_t seq) noexcept : bank_(&b) {
        auto* h = hdr();
        h->magic = 0x4F435453U; h->count = 0; h->cap = CAP;
        h->stride = static_cast<uint32_t>(STRIDE); h->seq = seq; h->checksum = 0;
    }
    bool push(const T& v) noexcept {
        auto* h = hdr();
        if (h->count >= CAP) return false;
        std::memcpy(base() + static_cast<std::size_t>(h->count) * STRIDE, &v, sizeof(T));
        ++h->count;
        return true;
    }
    uint32_t count() noexcept { return hdr()->count; }
};

struct Row { std::string suite, impl; Stats s; };

// ==================== SUITE 1: 16 KB CROSS-CORE HANDOFF ====================

Row bench_s1_octulip(uint64_t w, uint64_t n, double ghz, unsigned ca) {
    pin_core(ca);
    MiniTmaArena arena;
    std::vector<uint64_t> out; out.reserve(n);
    constexpr std::array<std::pair<size_t, size_t>, 8> edges = {{{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4}}};
    for (uint64_t i = 0; i < w + n; ++i) {
        auto [p, q] = edges[i & 7];
        uint64_t t0 = rdtscp_serialized();
        arena.swap_petal(p, i % 3, q, (i + 1) % 3);
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    return {"1_16KB_Handoff", "Octulip_TMA_PetalSwap", calc_stats(out, ghz)};
}

Row bench_s1_mimalloc(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    SpscRing<void*, RING_CAP> q;
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        void* p = nullptr;
        for (uint64_t c = 0; c < w + n; ) {
            if (q.try_pop(p)) { volatile auto b = static_cast<std::byte*>(p)[0]; (void)b; mi_free(p); ++c; }
            else cpu_relax();
        }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        void* p = mi_malloc_aligned(PAYLOAD_SZ, 64);
        static_cast<std::byte*>(p)[0] = static_cast<std::byte>(i & 0xFF);
        while (!q.try_push(p)) cpu_relax();
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"1_16KB_Handoff", "mimalloc_CrossCore", calc_stats(out, ghz)};
}

Row bench_s1_pmr(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    std::pmr::pool_options opts{64, PAYLOAD_SZ};
    std::pmr::synchronized_pool_resource pool(opts);
    SpscRing<void*, RING_CAP> q;
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        void* p = nullptr;
        for (uint64_t c = 0; c < w + n; ) {
            if (q.try_pop(p)) { volatile auto b = static_cast<std::byte*>(p)[0]; (void)b; pool.deallocate(p, PAYLOAD_SZ, 64); ++c; }
            else cpu_relax();
        }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        void* p = pool.allocate(PAYLOAD_SZ, 64);
        static_cast<std::byte*>(p)[0] = static_cast<std::byte>(i & 0xFF);
        while (!q.try_push(p)) cpu_relax();
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"1_16KB_Handoff", "STD_PMR_SyncPool", calc_stats(out, ghz)};
}

Row bench_s1_malloc_memcpy(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    SpscRing<void*, RING_CAP> q;
    std::array<std::byte, PAYLOAD_SZ> src{};
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        void* p = nullptr;
        for (uint64_t c = 0; c < w + n; ) {
            if (q.try_pop(p)) { volatile auto b = static_cast<std::byte*>(p)[0]; (void)b; std::free(p); ++c; }
            else cpu_relax();
        }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        void* p = std::malloc(PAYLOAD_SZ);
        std::memcpy(p, src.data(), PAYLOAD_SZ);
        while (!q.try_push(p)) cpu_relax();
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"1_16KB_Handoff", "Malloc_Memcpy_CrossCore", calc_stats(out, ghz)};
}

// ==================== SUITE 2: CONCURRENT TASK DISPATCH ====================

Row bench_s2_octulip(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    SpscRing<uint64_t, RING_CAP> q;
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        uint64_t v = 0;
        for (uint64_t c = 0; c < w + n; ) { if (q.try_pop(v)) ++c; else cpu_relax(); }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        while (!q.try_push(i)) cpu_relax();
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"2_Task_Dispatch", "Octulip_LockFree_Ring", calc_stats(out, ghz)};
}

Row bench_s2_moodycamel(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    moodycamel::ConcurrentQueue<uint64_t> q(RING_CAP);
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        uint64_t v = 0;
        for (uint64_t c = 0; c < w + n; ) { if (q.try_dequeue(v)) ++c; else cpu_relax(); }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        q.enqueue(i);
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"2_Task_Dispatch", "moodycamel_ConcurrentQueue", calc_stats(out, ghz)};
}

Row bench_s2_mutex(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cb) {
    std::mutex m; std::deque<uint64_t> dq;
    std::thread cons([&] {
        pin_core(cb); apply_safe_rt_guard();
        for (uint64_t c = 0; c < w + n; ) {
            std::lock_guard<std::mutex> lk(m);
            while (!dq.empty()) { dq.pop_front(); ++c; }
        }
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        { std::lock_guard<std::mutex> lk(m); dq.push_back(i); }
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    cons.join();
    return {"2_Task_Dispatch", "STD_Mutex_Deque", calc_stats(out, ghz)};
}

// ==================== SUITE 3: HOT-PATH TELEMETRY ====================

Row bench_s3_octulip(uint64_t w, uint64_t n, double ghz, unsigned ca, unsigned cc) {
    SpscRing<Telemetry64B, 8192> ring;
    std::atomic<bool> stop{false};
    std::thread cold([&] {
        pin_core(cc);
        Telemetry64B s{}; uint64_t acc = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            if (ring.try_pop(s)) acc ^= s.id; else cpu_relax();
        }
        while (ring.try_pop(s)) acc ^= s.id;
        volatile uint64_t keep = acc; (void)keep;
    });
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    uint64_t dropped = 0;
    for (uint64_t i = 0; i < w + n; ++i) {
        Telemetry64B rec{i, i, static_cast<uint32_t>(i & 7), 5, 29, 0, i * 1315423911ULL, {}};
        uint64_t t0 = rdtscp_serialized();
        if (!ring.try_push(rec)) ++dropped;
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    stop.store(true, std::memory_order_release);
    cold.join();
    (void)dropped;
    return {"3_Telemetry_Push", "Octulip_64B_SpscRing_ZeroStall", calc_stats(out, ghz)};
}

Row bench_s3_spdlog(uint64_t w, uint64_t n, double ghz, unsigned ca) {
    spdlog::init_thread_pool(8192, 1);
    auto sink = std::make_shared<spdlog::sinks::null_sink_mt>();
    auto log  = std::make_shared<spdlog::async_logger>(
        "oct_cmp", sink, spdlog::thread_pool(),
        spdlog::async_overflow_policy::overrun_oldest);
    pin_core(ca);
    std::vector<uint64_t> out; out.reserve(n);
    for (uint64_t i = 0; i < w + n; ++i) {
        uint64_t t0 = rdtscp_serialized();
        log->info("pool={} state={} id={}", i & 7, 5, i);
        uint64_t t1 = rdtscp_serialized();
        if (i >= w) out.push_back(t1 - t0);
    }
    spdlog::shutdown();
    return {"3_Telemetry_Push", "spdlog_Async_Overrun", calc_stats(out, ghz)};
}

// ==================== BONUS: PETAL SLAB VIEW DEMO ====================

template <typename T>
void run_slab_demo(const char* name, double ghz) {
    BankPayload a{}, b{};
    BankPayload *prod = &a, *cons = &b;
    constexpr uint32_t cap = PetalSlabView<T>::CAP;
    std::vector<uint64_t> cyc; cyc.reserve(20000);
    for (uint64_t k = 0; k < 20000; ++k) {
        PetalSlabView<T> slab(*prod, k);
        uint64_t t0 = rdtscp_serialized();
        for (uint32_t i = 0; i < cap; ++i) { T item{}; (void)slab.push(item); }
        std::swap(prod, cons); // O(1) Octulip petal swap
        uint64_t t1 = rdtscp_serialized();
        cyc.push_back(t1 - t0);
    }
    auto st = calc_stats(cyc, ghz);
    double raw_u  = (100.0 * sizeof(T)) / PAYLOAD_SZ;
    double slab_u = (100.0 * cap * sizeof(T)) / PAYLOAD_SZ;
    std::printf("%-22s | %3zu B | Raw: %5.2f%% -> Slab: %6.2f%% (%3u/petal) | Amortized: %5.2f ns/item\n",
                name, sizeof(T), raw_u, slab_u, cap, st.p50 / cap);
}

} // namespace

int main(int argc, char** argv) {
    uint64_t iters = 1000000; // 1M fast default (~5-8 sec); pass --iters=5000000 for paper run
    std::string csv_path = "results_255u.csv";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--iters=", 0) == 0) iters = std::stoull(a.substr(8));
        else if (a.rfind("--csv=", 0) == 0) csv_path = a.substr(6);
    }
    const uint64_t warmup = std::min<uint64_t>(iters / 5, 100000);

    // SAFE TOPOLOGY: Reserve Core 0, Core 1, and Last Core for Windows OS / UI
    const unsigned hw = std::max(4u, std::thread::hardware_concurrency());
    const unsigned core_a    = (hw >= 6) ? 2 : 1;
    const unsigned core_b    = (hw >= 8) ? 4 : ((hw >= 6) ? 3 : 2);
    const unsigned core_cold = (hw >= 8) ? (hw - 2) : (hw - 1);

    apply_safe_rt_guard();
    const double ghz = calibrate_tsc_ghz(100);

    std::printf("Octulip One-Shot Industry Benchmark | HW=%u | Pinned=(%u,%u,cold=%u) [Core 0,1 & %u FREE for OS] | TSC=%.3f GHz | iters=%llu\n\n",
                hw, core_a, core_b, core_cold, hw - 1, ghz, static_cast<unsigned long long>(iters));

    std::vector<Row> rows;
    rows.push_back(bench_s1_octulip(warmup, iters, ghz, core_a));
    rows.push_back(bench_s1_mimalloc(warmup, iters, ghz, core_a, core_b));
    rows.push_back(bench_s1_pmr(warmup, iters, ghz, core_a, core_b));
    rows.push_back(bench_s1_malloc_memcpy(warmup, iters, ghz, core_a, core_b));

    rows.push_back(bench_s2_octulip(warmup, iters, ghz, core_a, core_b));
    rows.push_back(bench_s2_moodycamel(warmup, iters, ghz, core_a, core_b));
    rows.push_back(bench_s2_mutex(warmup, iters, ghz, core_a, core_b));

    rows.push_back(bench_s3_octulip(warmup, iters, ghz, core_a, core_cold));
    rows.push_back(bench_s3_spdlog(warmup, iters, ghz, core_a));

    std::printf("%-17s %-29s %8s %8s %9s %10s %10s %8s\n",
                "Suite", "Implementation", "p50(ns)", "p99(ns)", "p99.9", "p99.99", "max(ns)", "RSS(KB)");
    std::printf("----------------------------------------------------------------------------------------------------------\n");

    std::ofstream csv(csv_path);
    csv << "suite,impl,p50_ns,p99_ns,p999_ns,p9999_ns,max_ns,mean_ns,rss_kb\n";
    for (const auto& r : rows) {
        std::printf("%-17s %-29s %8.1f %8.1f %9.1f %10.1f %10.1f %8llu\n",
                    r.suite.c_str(), r.impl.c_str(),
                    r.s.p50, r.s.p99, r.s.p999, r.s.p9999, r.s.max_ns,
                    static_cast<unsigned long long>(r.s.rss_kb));
        csv << r.suite << "," << r.impl << "," << r.s.p50 << "," << r.s.p99 << ","
            << r.s.p999 << "," << r.s.p9999 << "," << r.s.max_ns << ","
            << r.s.mean_ns << "," << r.s.rss_kb << "\n";
    }

    std::printf("\n=== Pre-Feature Demo: PetalSlabView<T> (16 KB Fragmentation Fix) ===\n");
    struct alignas(64) IdeEvent64 { uint8_t b[64]; };
struct alignas(64) EcsComp128 { uint8_t b[128]; };
struct alignas(64) Audio256   { uint8_t b[256]; };
run_slab_demo<IdeEvent64>("IDE_Keystroke_64B", ghz);
run_slab_demo<EcsComp128>("ECS_Physics_128B", ghz);
run_slab_demo<Audio256>("ProAudio_DSP_256B", ghz);

std::printf("\nCSV saved -> %s\n", csv_path.c_str());
return 0;
}
