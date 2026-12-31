// ============================================================================
// benchmarks/micro/bench_tulip_mpmc_vs_rmw_free.cpp
//
// Head-to-head comparison:
//   1. OctahedralMemorySupervisor (MPMC, 24-line PetalSlot + TTAS, 7 CAS/cycle)
//   2. SpscTulipSupervisor        (Single-Owner, RMW-Free, 0 CAS/cycle)
//
// Mode A: Single-thread uncontended full Feed->Grain->Harvest cycle latency
//         (isolates pure LOCK CMPXCHG vs plain mov/acquire-release savings).
// Mode B: 3-thread pinned concurrent Feed->Grain->Harvest pipeline throughput
//         & end-to-end integrity across 3 distinct non-Core-0 physical cores.
// ============================================================================

#include "core/topology.h"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/spsc_tulip_supervisor.hpp"

#include <hdr/hdr_histogram.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <latch>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
  #if defined(_MSC_VER) && !defined(__clang__)
    #include <intrin.h>
  #else
    #include <immintrin.h>
  #endif
#elif defined(__linux__)
  #include <pthread.h>
  #include <sched.h>
#endif

namespace {

constexpr uint64_t kWarmupCycles = 50'000ULL;
constexpr uint64_t kMeasuredSingleCycles = 500'000ULL;
constexpr uint64_t kMeasuredPipeCycles = 200'000ULL;
constexpr uint8_t kPool = 0;

inline uint64_t read_timestamp() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    uint32_t lo = 0, hi = 0, aux = 0;
    __asm__ __volatile__("lfence\n\trdtscp\n\tlfence"
                         : "=a"(lo), "=d"(hi), "=c"(aux)
                         :
                         : "memory");
    return (static_cast<uint64_t>(hi) << 32U) | static_cast<uint64_t>(lo);
#else
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
#endif
}

inline double calibrate_ns_per_tick(int millis = 100) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const uint64_t c0 = read_timestamp();
    std::this_thread::sleep_for(std::chrono::milliseconds(millis));
    const uint64_t c1 = read_timestamp();
    const auto t1 = Clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
    return (ns > 0 && c1 > c0) ? (static_cast<double>(ns) / static_cast<double>(c1 - c0)) : 1.0;
#else
    (void)millis;
    return 1.0;
#endif
}

inline bool pin_current_thread(uint32_t core_id) noexcept {
#if defined(_WIN32)
    return ::SetThreadAffinityMask(::GetCurrentThread(), DWORD_PTR{1} << (core_id % 64U)) != 0;
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core_id % static_cast<uint32_t>(CPU_SETSIZE), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set) == 0;
#else
    (void)core_id;
    return false;
#endif
}

struct ThreeCores {
    uint32_t c0{0}, c1{0}, c2{0};
};

ThreeCores select_three_cores() {
    const auto topo = octulip::core::detect_cpu_topology();
    std::vector<uint32_t> chosen;
    const size_t e_count = std::min<size_t>(topo.e_core_count, topo.worker_order.size());
    for (size_t i = e_count; i < topo.worker_order.size() && chosen.size() < 3; ++i) {
        if (topo.worker_order[i] != 0U && std::ranges::find(chosen, topo.worker_order[i]) == chosen.end()) {
            chosen.push_back(topo.worker_order[i]);
        }
    }
    for (size_t i = 0; i < e_count && chosen.size() < 3; ++i) {
        if (topo.worker_order[i] != 0U && std::ranges::find(chosen, topo.worker_order[i]) == chosen.end()) {
            chosen.push_back(topo.worker_order[i]);
        }
    }
    const uint32_t hw = std::max<uint32_t>(1U, std::thread::hardware_concurrency());
    while (chosen.size() < 3) {
        chosen.push_back(static_cast<uint32_t>(chosen.size() + 1) % hw);
    }
    return {chosen[0], chosen[1], chosen[2]};
}

class Hdr {
public:
    Hdr() {
        hdr_histogram* raw = nullptr;
        if (hdr_init(1, 1'000'000'000LL, 3, &raw) != 0 || !raw) std::abort();
        h_.reset(raw);
    }
    void record(int64_t ns) noexcept {
        hdr_record_value(h_.get(), std::clamp<int64_t>(ns, 1, 1'000'000'000LL));
    }
    int64_t p(double q) const noexcept { return hdr_value_at_percentile(h_.get(), q); }
    int64_t max() const noexcept { return hdr_max(h_.get()); }
private:
    struct Del { void operator()(hdr_histogram* p) const noexcept { if (p) hdr_close(p); } };
    std::unique_ptr<hdr_histogram, Del> h_{};
};

struct Result {
    int64_t p50{0}, p99{0}, p999{0}, p9999{0}, max{0};
    double single_mops{0.0};
    double pipe_mops{0.0};
};

template <typename Sup>
Result run_bench(std::string_view label, const ThreeCores& cores, double ns_per_tick) {
    Result out{};

    // Mode A: Single-thread uncontended full cycle (Feed -> Grain -> Harvest)
    {
        Sup sup;
        if (!sup.initialize()) std::abort();
        (void)pin_current_thread(cores.c0);

        for (uint64_t i = 0; i < kWarmupCycles; ++i) {
            auto* f = sup.grant_feed_slot(kPool);
            if (!f) std::abort();
            sup.commit_feed(kPool, 64);
            auto* g = sup.grant_grain_slot(kPool);
            if (!g) std::abort();
            sup.commit_grain(kPool);
            auto* h = sup.grant_harvest_slot(kPool);
            if (!h) std::abort();
            sup.release_harvest_slot(kPool);
        }

        Hdr hist;
        const auto w0 = std::chrono::steady_clock::now();
        for (uint64_t i = 1; i <= kMeasuredSingleCycles; ++i) {
            const uint64_t t0 = read_timestamp();
            auto* f = sup.grant_feed_slot(kPool);
            std::memcpy(f->data, &i, sizeof(i));
            sup.commit_feed(kPool, 8);
            auto* g = sup.grant_grain_slot(kPool);
            uint64_t v = 0;
            std::memcpy(&v, g->data, sizeof(v));
            sup.commit_grain(kPool);
            auto* h = sup.grant_harvest_slot(kPool);
            (void)h;
            sup.release_harvest_slot(kPool);
            const uint64_t t1 = read_timestamp();
            if (v != i) std::abort();
            hist.record(static_cast<int64_t>(std::llround(static_cast<double>(t1 - t0) * ns_per_tick)));
        }
        const auto w1 = std::chrono::steady_clock::now();
        const double s = std::chrono::duration<double>(w1 - w0).count();
        out.single_mops = (s > 0.0) ? (static_cast<double>(kMeasuredSingleCycles) / (s * 1e6)) : 0.0;
        out.p50 = hist.p(50.0);
        out.p99 = hist.p(99.0);
        out.p999 = hist.p(99.9);
        out.p9999 = hist.p(99.99);
        out.max = hist.max();
    }

    // Mode B: 3-thread concurrent Feed -> Grain -> Harvest pipeline
    {
        Sup sup;
        if (!sup.initialize()) std::abort();
        std::latch ready(3);
        std::latch done_warmup(3);

        const uint64_t total = kWarmupCycles + kMeasuredPipeCycles;

        uint64_t feed_xor = 0;
        uint64_t grain_xor = 0;
        uint64_t harvest_xor = 0;

        std::jthread feed([&]() {
            (void)pin_current_thread(cores.c0);
            ready.arrive_and_wait();
            for (uint64_t seq = 1; seq <= total; ++seq) {
                octulip::core::BankPayload* p = nullptr;
                while ((p = sup.grant_feed_slot(kPool)) == nullptr) octulip::core::cpu_relax();
                std::memcpy(p->data, &seq, sizeof(seq));
                feed_xor ^= seq;
                sup.commit_feed(kPool, 8);
                if (seq == kWarmupCycles) done_warmup.arrive_and_wait();
            }
        });

        std::jthread grain([&]() {
            (void)pin_current_thread(cores.c1);
            ready.arrive_and_wait();
            for (uint64_t seq = 1; seq <= total; ++seq) {
                octulip::core::BankPayload* p = nullptr;
                while ((p = sup.grant_grain_slot(kPool)) == nullptr) octulip::core::cpu_relax();
                uint64_t v = 0;
                std::memcpy(&v, p->data, sizeof(v));
                if constexpr (std::is_same_v<Sup, octulip::supervisor::SpscTulipSupervisor>) {
                    if (v != seq) {
                        std::fprintf(stderr, "[%.*s] grain FIFO mismatch\n", static_cast<int>(label.size()), label.data());
                        std::abort();
                    }
                }
                grain_xor ^= v;
                sup.commit_grain(kPool);
                if (seq == kWarmupCycles) done_warmup.arrive_and_wait();
            }
        });

        std::chrono::steady_clock::time_point t0{}, t1{};
        std::jthread harvest([&]() {
            (void)pin_current_thread(cores.c2);
            ready.arrive_and_wait();
            for (uint64_t seq = 1; seq <= total; ++seq) {
                octulip::core::BankPayload* p = nullptr;
                while ((p = sup.grant_harvest_slot(kPool)) == nullptr) octulip::core::cpu_relax();
                uint64_t v = 0;
                std::memcpy(&v, p->data, sizeof(v));
                if constexpr (std::is_same_v<Sup, octulip::supervisor::SpscTulipSupervisor>) {
                    if (v != seq) {
                        std::fprintf(stderr, "[%.*s] harvest FIFO mismatch\n", static_cast<int>(label.size()), label.data());
                        std::abort();
                    }
                }
                harvest_xor ^= v;
                sup.release_harvest_slot(kPool);
                if (seq == kWarmupCycles) {
                    done_warmup.arrive_and_wait();
                    t0 = std::chrono::steady_clock::now();
                }
            }
            t1 = std::chrono::steady_clock::now();
        });

        feed.join();
        grain.join();
        harvest.join();
        if (feed_xor != grain_xor || feed_xor != harvest_xor) {
            std::fprintf(stderr, "[%.*s] checksum mismatch\n", static_cast<int>(label.size()), label.data());
            std::abort();
        }
        const double s = std::chrono::duration<double>(t1 - t0).count();
        out.pipe_mops = (s > 0.0) ? (static_cast<double>(kMeasuredPipeCycles) / (s * 1e6)) : 0.0;
    }

    return out;
}

void print_row(std::string_view name, const Result& r) {
    std::printf("%-30.*s | p50=%4lld ns | p99=%5lld ns | p99.9=%6lld ns | p99.99=%7lld ns | max=%8lld ns | 1T=%5.2f Mcyc/s | 3T=%5.2f Mcyc/s\n",
                static_cast<int>(name.size()), name.data(),
                static_cast<long long>(r.p50),
                static_cast<long long>(r.p99),
                static_cast<long long>(r.p999),
                static_cast<long long>(r.p9999),
                static_cast<long long>(r.max),
                r.single_mops,
                r.pipe_mops);
}

} // namespace

int main() {
    const ThreeCores cores = select_three_cores();
    const double ns_per_tick = calibrate_ns_per_tick(100);
    std::printf("========================================================================================================================================\n");
    std::printf("Octulip Tulip Supervisor Benchmark: MPMC (7 CAS, TTAS) vs SpscTulipSupervisor (0 CAS, RMW-Free)\n");
    std::printf("Pinned cores: feed=%u, grain=%u, harvest=%u | 1T cycles=%llu | 3T cycles=%llu | ns/tick=%.4f\n",
                cores.c0, cores.c1, cores.c2,
                static_cast<unsigned long long>(kMeasuredSingleCycles),
                static_cast<unsigned long long>(kMeasuredPipeCycles),
                ns_per_tick);
    std::printf("----------------------------------------------------------------------------------------------------------------------------------------\n");

    const auto mpmc = run_bench<octulip::supervisor::OctahedralMemorySupervisor>("OctahedralSupervisor (7-CAS)", cores, ns_per_tick);
    const auto rmwf = run_bench<octulip::supervisor::SpscTulipSupervisor>("SpscTulipSupervisor (0-CAS)", cores, ns_per_tick);
    print_row("OctahedralSupervisor (7-CAS)", mpmc);
    print_row("SpscTulipSupervisor (0-CAS)", rmwf);
    std::printf("========================================================================================================================================\n");
    return 0;
}
