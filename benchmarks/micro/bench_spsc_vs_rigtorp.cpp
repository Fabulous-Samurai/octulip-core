// ============================================================================
// benchmarks/micro/bench_spsc_vs_rigtorp.cpp
//
// Comparative SPSC microbenchmark:
//   1. octulip::storage::SpscRing<Payload64> (storage/duckdb_telemetry_bridge.hpp)
//   2. rigtorp::SPSCQueue<Payload64>         (rigtorp/SPSCQueue.h)
//
// Modes:
//   - Mode A: Ping-pong one-way handoff latency (RTT / 2) via calibrated
//             RDTSCP+LFENCE (steady_clock fallback on non-x86) + HdrHistogram_c.
//   - Mode B: Unidirectional streaming throughput (Mops/sec) with strict FIFO
//             sequence & payload integrity verification (0 loss, 0 corruption).
// ============================================================================

#include "include/config.hpp"
#include "core/topology.h"
#include "storage/duckdb_telemetry_bridge.hpp"

#include <hdr/hdr_histogram.h>
#include <rigtorp/SPSCQueue.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <latch>
#include <memory>
#include <string_view>
#include <thread>
#include <type_traits>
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

constexpr std::size_t kQueueCapacity{4096uz};
constexpr std::uint64_t kPingPongWarmup{100'000ULL};
constexpr std::uint64_t kPingPongMeasured{500'000ULL};
constexpr std::uint64_t kStreamWarmup{100'000ULL};
constexpr std::uint64_t kStreamMeasured{1'000'000ULL};
constexpr std::int64_t kHistMinNs{1LL};
constexpr std::int64_t kHistMaxNs{1'000'000'000LL};
constexpr int kHistSigFigs{3};

/// Fixed 64-byte cache-line-aligned payload shared identically by both queues.
struct alignas(64) Payload64
{
    std::uint64_t seq{0};
    std::array<std::uint64_t, 7> words{};
};
static_assert(sizeof(Payload64) == 64, "Payload64 must be exactly 64 bytes");
static_assert(std::is_trivially_copyable_v<Payload64>, "Payload64 must be trivially copyable");

/// Builds a deterministic 64-byte payload for sequence number `seq`.
[[nodiscard]] inline Payload64 make_payload(std::uint64_t seq) noexcept
{
    Payload64 p{};
    p.seq = seq;
    for (std::size_t i{0uz}; i < p.words.size(); ++i)
    {
        p.words[i] = seq ^ (0x9e3779b97f4a7c15ULL * static_cast<std::uint64_t>(i + 1uz));
    }
    return p;
}

/// Verifies strict FIFO sequence and word integrity; aborts immediately on mismatch.
inline void verify_payload_or_abort(const Payload64& p, std::uint64_t expected_seq, std::string_view label) noexcept
{
    if (p.seq != expected_seq)
    {
        std::fprintf(stderr,
                     "[%.*s] FIFO sequence mismatch: expected=%llu got=%llu\n",
                     static_cast<int>(label.size()),
                     label.data(),
                     static_cast<unsigned long long>(expected_seq),
                     static_cast<unsigned long long>(p.seq));
        std::abort();
    }
    for (std::size_t i{0uz}; i < p.words.size(); ++i)
    {
        const std::uint64_t expected_word{
            expected_seq ^ (0x9e3779b97f4a7c15ULL * static_cast<std::uint64_t>(i + 1uz))};
        if (p.words[i] != expected_word)
        {
            std::fprintf(stderr,
                         "[%.*s] Payload corruption at seq=%llu word=%zu\n",
                         static_cast<int>(label.size()),
                         label.data(),
                         static_cast<unsigned long long>(expected_seq),
                         i);
            std::abort();
        }
    }
}

/// Serialized timestamp reader: RDTSCP+LFENCE on x86_64, steady_clock ns otherwise.
[[nodiscard]] inline std::uint64_t read_timestamp() noexcept
{
#if defined(__x86_64__) || defined(_M_X64)
  #if defined(_MSC_VER) && !defined(__clang__)
    unsigned int aux{0};
    _mm_lfence();
    const std::uint64_t tsc{__rdtscp(&aux)};
    _mm_lfence();
    return tsc;
  #else
    std::uint32_t lo{0};
    std::uint32_t hi{0};
    std::uint32_t aux{0};
    __asm__ __volatile__("lfence\n\trdtscp\n\tlfence"
                         : "=a"(lo), "=d"(hi), "=c"(aux)
                         :
                         : "memory");
    return (static_cast<std::uint64_t>(hi) << 32U) | static_cast<std::uint64_t>(lo);
  #endif
#else
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
#endif
}

/// Calibrates nanoseconds per timestamp tick over 100 ms on x86_64 (1.0 on steady_clock fallback).
[[nodiscard]] inline double calibrate_ns_per_tick(int millis = 100) noexcept
{
#if defined(__x86_64__) || defined(_M_X64)
    using Clock = std::chrono::steady_clock;
    // Brief warmup before calibration to avoid cold-start clock skew.
    const auto warm_end{Clock::now() + std::chrono::milliseconds(30)};
    while (Clock::now() < warm_end)
    {
        octulip::core::cpu_relax();
    }

    const auto t0{Clock::now()};
    const std::uint64_t c0{read_timestamp()};
    std::this_thread::sleep_for(std::chrono::milliseconds(millis));
    const std::uint64_t c1{read_timestamp()};
    const auto t1{Clock::now()};

    const auto elapsed_ns{std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()};
    if (elapsed_ns > 0 && c1 > c0)
    {
        return static_cast<double>(elapsed_ns) / static_cast<double>(c1 - c0);
    }
    return 1.0;
#else
    (void)millis;
    return 1.0;
#endif
}

/// Pins the calling thread to logical processor `core_id`.
inline bool pin_current_thread(std::uint32_t core_id) noexcept
{
#if defined(_WIN32)
    const DWORD_PTR mask{DWORD_PTR{1} << (core_id % 64U)};
    return ::SetThreadAffinityMask(::GetCurrentThread(), mask) != 0;
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core_id % static_cast<std::uint32_t>(CPU_SETSIZE), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set) == 0;
#else
    (void)core_id;
    return false;
#endif
}

struct CorePair
{
    std::uint32_t core_a{0};
    std::uint32_t core_b{0};
    bool used_fallback{false};
};

/// Selects 2 distinct non-Core-0 physical P-cores via `detect_cpu_topology()`, falling back safely
/// to `core_idx % std::max(1u, hardware_concurrency())` when < 2 non-Core-0 physical cores exist.
[[nodiscard]] inline CorePair select_two_physical_cores()
{
    const auto topo{octulip::core::detect_cpu_topology()};
    std::vector<std::uint32_t> p_cores;
    std::vector<std::uint32_t> other_phys;

    const std::size_t e_count{std::min<std::size_t>(topo.e_core_count, topo.worker_order.size())};
    for (std::size_t i{e_count}; i < topo.worker_order.size(); ++i)
    {
        if (topo.worker_order[i] != 0U)
        {
            p_cores.push_back(topo.worker_order[i]);
        }
    }
    for (std::size_t i{0uz}; i < e_count; ++i)
    {
        if (topo.worker_order[i] != 0U)
        {
            other_phys.push_back(topo.worker_order[i]);
        }
    }

    std::vector<std::uint32_t> chosen;
    chosen.reserve(2uz);
    for (const std::uint32_t c : p_cores)
    {
        if (std::ranges::find(chosen, c) == chosen.end())
        {
            chosen.push_back(c);
            if (chosen.size() == 2uz)
            {
                return CorePair{chosen[0], chosen[1], false};
            }
        }
    }
    for (const std::uint32_t c : other_phys)
    {
        if (std::ranges::find(chosen, c) == chosen.end())
        {
            chosen.push_back(c);
            if (chosen.size() == 2uz)
            {
                return CorePair{chosen[0], chosen[1], false};
            }
        }
    }

    const std::uint32_t hw{std::max<std::uint32_t>(1U, std::thread::hardware_concurrency())};
    return CorePair{1U % hw, 2U % hw, true};
}

/// RAII wrapper around `hdr_histogram` configured for [1 ns, 1 s] at 3 sig-figs.
class HdrHistogram
{
public:
    HdrHistogram()
    {
        hdr_histogram* raw{nullptr};
        if (hdr_init(kHistMinNs, kHistMaxNs, kHistSigFigs, &raw) != 0 || raw == nullptr)
        {
            std::fprintf(stderr, "Failed to allocate HdrHistogram\n");
            std::abort();
        }
        hist_.reset(raw);
    }

    void record_ns(std::int64_t latency_ns) noexcept
    {
        const auto clamped{std::clamp<std::int64_t>(latency_ns, kHistMinNs, kHistMaxNs)};
        hdr_record_value(hist_.get(), clamped);
    }

    [[nodiscard]] std::int64_t percentile(double p) const noexcept
    {
        return hdr_value_at_percentile(hist_.get(), p);
    }

    [[nodiscard]] std::int64_t max() const noexcept
    {
        return hdr_max(hist_.get());
    }

    [[nodiscard]] std::int64_t count() const noexcept
    {
        return hist_->total_count;
    }

private:
    struct Deleter
    {
        void operator()(hdr_histogram* h) const noexcept
        {
            if (h != nullptr)
            {
                hdr_close(h);
            }
        }
    };

    std::unique_ptr<hdr_histogram, Deleter> hist_{};
};

/// Uniform adapter for `octulip::storage::SpscRing<Payload64>`.
class OctulipSpscAdapter
{
public:
    explicit OctulipSpscAdapter(std::size_t capacity)
        : ring_{capacity}
    {
    }

    [[nodiscard]] bool try_push(const Payload64& item) noexcept
    {
        return ring_.push(item);
    }

    [[nodiscard]] bool try_pop(Payload64& out) noexcept
    {
        return ring_.pop(out);
    }

private:
    octulip::storage::SpscRing<Payload64> ring_;
};

/// Uniform adapter for `rigtorp::SPSCQueue<Payload64>`.
class RigtorpSpscAdapter
{
public:
    explicit RigtorpSpscAdapter(std::size_t capacity)
        : queue_{capacity}
    {
    }

    [[nodiscard]] bool try_push(const Payload64& item) noexcept
    {
        return queue_.try_push(item);
    }

    [[nodiscard]] bool try_pop(Payload64& out) noexcept
    {
        if (Payload64* front_ptr{queue_.front()}; front_ptr != nullptr)
        {
            out = *front_ptr;
            queue_.pop();
            return true;
        }
        return false;
    }

private:
    rigtorp::SPSCQueue<Payload64> queue_;
};

struct SpscBenchResult
{
    std::int64_t p50_ns{0};
    std::int64_t p99_ns{0};
    std::int64_t p99_9_ns{0};
    std::int64_t p99_99_ns{0};
    std::int64_t max_ns{0};
    double pingpong_mops{0.0};
    double stream_mops{0.0};
    std::uint64_t verified_stream_ops{0};
};

template <typename QueueAdapter>
[[nodiscard]] SpscBenchResult run_spsc_suite(
    std::string_view name,
    const CorePair& cores,
    double ns_per_tick)
{
    SpscBenchResult res{};

    // ------------------------------------------------------------------------
    // Mode A: Ping-Pong One-Way Handoff Latency (RTT / 2 measured on producer)
    // ------------------------------------------------------------------------
    {
        QueueAdapter fwd{kQueueCapacity};
        QueueAdapter rev{kQueueCapacity};
        HdrHistogram hist{};
        std::latch ready_latch{2};

        const std::uint64_t total_pp{kPingPongWarmup + kPingPongMeasured};

        std::jthread responder([&]() {
            (void)pin_current_thread(cores.core_b);
            ready_latch.arrive_and_wait();

            Payload64 msg{};
            for (std::uint64_t seq{1ULL}; seq <= total_pp; ++seq)
            {
                while (!fwd.try_pop(msg))
                {
                    octulip::core::cpu_relax();
                }
                verify_payload_or_abort(msg, seq, name);
                while (!rev.try_push(msg))
                {
                    octulip::core::cpu_relax();
                }
            }
        });

        (void)pin_current_thread(cores.core_a);
        ready_latch.arrive_and_wait();

        Payload64 reply{};
        for (std::uint64_t seq{1ULL}; seq <= kPingPongWarmup; ++seq)
        {
            const Payload64 req{make_payload(seq)};
            while (!fwd.try_push(req))
            {
                octulip::core::cpu_relax();
            }
            while (!rev.try_pop(reply))
            {
                octulip::core::cpu_relax();
            }
            verify_payload_or_abort(reply, seq, name);
        }

        const auto wall_t0{std::chrono::steady_clock::now()};
        for (std::uint64_t seq{kPingPongWarmup + 1ULL}; seq <= total_pp; ++seq)
        {
            const Payload64 req{make_payload(seq)};
            const std::uint64_t tsc0{read_timestamp()};
            while (!fwd.try_push(req))
            {
                octulip::core::cpu_relax();
            }
            while (!rev.try_pop(reply))
            {
                octulip::core::cpu_relax();
            }
            const std::uint64_t tsc1{read_timestamp()};
            verify_payload_or_abort(reply, seq, name);

            const double rtt_ns{
                (tsc1 > tsc0) ? (static_cast<double>(tsc1 - tsc0) * ns_per_tick) : 1.0};
            const auto one_way_ns{static_cast<std::int64_t>(std::llround(rtt_ns * 0.5))};
            hist.record_ns(one_way_ns);
        }
        const auto wall_t1{std::chrono::steady_clock::now()};
        responder.join();

        const double elapsed_s{std::chrono::duration<double>(wall_t1 - wall_t0).count()};
        // 2 one-way handoffs per round trip.
        res.pingpong_mops = (elapsed_s > 0.0)
            ? ((static_cast<double>(kPingPongMeasured) * 2.0) / (elapsed_s * 1e6))
            : 0.0;
        res.p50_ns = hist.percentile(50.0);
        res.p99_ns = hist.percentile(99.0);
        res.p99_9_ns = hist.percentile(99.9);
        res.p99_99_ns = hist.percentile(99.99);
        res.max_ns = hist.max();
    }

    // ------------------------------------------------------------------------
    // Mode B: Unidirectional Streaming Throughput + FIFO Integrity
    // ------------------------------------------------------------------------
    {
        QueueAdapter q{kQueueCapacity};
        std::latch ready_latch{2};
        std::latch warmup_latch{2};
        std::uint64_t consumed{0};

        std::jthread consumer([&]() {
            (void)pin_current_thread(cores.core_b);
            ready_latch.arrive_and_wait();

            Payload64 msg{};
            for (std::uint64_t seq{1ULL}; seq <= kStreamWarmup; ++seq)
            {
                while (!q.try_pop(msg))
                {
                    octulip::core::cpu_relax();
                }
                verify_payload_or_abort(msg, seq, name);
            }

            warmup_latch.arrive_and_wait();

            for (std::uint64_t seq{1ULL}; seq <= kStreamMeasured; ++seq)
            {
                while (!q.try_pop(msg))
                {
                    octulip::core::cpu_relax();
                }
                verify_payload_or_abort(msg, seq, name);
                ++consumed;
            }
        });

        (void)pin_current_thread(cores.core_a);
        ready_latch.arrive_and_wait();

        for (std::uint64_t seq{1ULL}; seq <= kStreamWarmup; ++seq)
        {
            const Payload64 msg{make_payload(seq)};
            while (!q.try_push(msg))
            {
                octulip::core::cpu_relax();
            }
        }

        warmup_latch.arrive_and_wait();

        const auto wall_t0{std::chrono::steady_clock::now()};
        for (std::uint64_t seq{1ULL}; seq <= kStreamMeasured; ++seq)
        {
            const Payload64 msg{make_payload(seq)};
            while (!q.try_push(msg))
            {
                octulip::core::cpu_relax();
            }
        }
        consumer.join();
        const auto wall_t1{std::chrono::steady_clock::now()};

        const double elapsed_s{std::chrono::duration<double>(wall_t1 - wall_t0).count()};
        res.verified_stream_ops = consumed;
        res.stream_mops = (elapsed_s > 0.0)
            ? (static_cast<double>(consumed) / (elapsed_s * 1e6))
            : 0.0;
    }

    return res;
}

void print_result(std::string_view name, const SpscBenchResult& r)
{
    std::printf(
        "%-26.*s | p50=%5lld ns | p99=%6lld ns | p99.9=%7lld ns | p99.99=%8lld ns | max=%9lld ns | pp=%6.2f Mops/s | stream=%6.2f Mops/s (verified=%llu, 0 loss)\n",
        static_cast<int>(name.size()),
        name.data(),
        static_cast<long long>(r.p50_ns),
        static_cast<long long>(r.p99_ns),
        static_cast<long long>(r.p99_9_ns),
        static_cast<long long>(r.p99_99_ns),
        static_cast<long long>(r.max_ns),
        r.pingpong_mops,
        r.stream_mops,
        static_cast<unsigned long long>(r.verified_stream_ops));
}

} // namespace

int main()
{
    const CorePair cores{select_two_physical_cores()};
    const double ns_per_tick{calibrate_ns_per_tick(100)};

    std::printf("========================================================================================================================================\n");
    std::printf("Octulip H3 Microbenchmark: SpscRing<64B> vs rigtorp::SPSCQueue<64B> (HdrHistogram_c sig_figs=3)\n");
    std::printf("Pinned cores: producer=%u, consumer=%u (%s) | payload=64B | capacity=%zu | ns/tick=%.4f\n",
                cores.core_a,
                cores.core_b,
                cores.used_fallback ? "hardware_concurrency fallback" : "non-Core-0 physical topology",
                kQueueCapacity,
                ns_per_tick);
    std::printf("Mode A: Ping-pong one-way handoff (RTT/2, warmup=%llu, measured=%llu)\n",
                static_cast<unsigned long long>(kPingPongWarmup),
                static_cast<unsigned long long>(kPingPongMeasured));
    std::printf("Mode B: Unidirectional streaming throughput + FIFO integrity (warmup=%llu, measured=%llu)\n",
                static_cast<unsigned long long>(kStreamWarmup),
                static_cast<unsigned long long>(kStreamMeasured));
    std::printf("----------------------------------------------------------------------------------------------------------------------------------------\n");

    const auto octulip_res{run_spsc_suite<OctulipSpscAdapter>("octulip::SpscRing", cores, ns_per_tick)};
    const auto rigtorp_res{run_spsc_suite<RigtorpSpscAdapter>("rigtorp::SPSCQueue", cores, ns_per_tick)};

    print_result("octulip::SpscRing", octulip_res);
    print_result("rigtorp::SPSCQueue", rigtorp_res);
    std::printf("========================================================================================================================================\n");

    return 0;
}
