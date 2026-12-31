// ============================================================================
// benchmarks/micro/bench_seqlock.cpp
//
// Comparative Seqlock microbenchmark:
//   1. octulip::telemetry::Seqlock<T> (include/telemetry/seqlock.hpp)
//      - 56B payload -> SingleLineStorage (seq_ + payload in one 64B line)
//      - 64B payload -> SplitLineStorage  (seq_ and payload on separate lines)
//   2. std::mutex + T snapshot guard
//   3. std::shared_mutex (Linux/POSIX) / Win32 SRWLOCK (Windows) + T snapshot guard
//
// Configurations:
//   - 1W-1R and 1W-2R pinned on distinct non-Core-0 physical cores via
//     detect_cpu_topology() (safe fallback when < 3 non-Core-0 cores exist).
//   - Every reader enforces words[i] == words[0] + i (0 torn reads).
//   - Separate Writer & Reader p50, p99, p99.9, p99.99, max (ns) via HdrHistogram_c.
// ============================================================================

#include "include/config.hpp"
#include "core/topology.h"
#include "include/telemetry/seqlock.hpp"

#include <hdr/hdr_histogram.h>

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
#include <mutex>
#if !defined(_WIN32)
  #include <shared_mutex>
#endif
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

constexpr int kWarmupMs{50};
constexpr int kMeasureMs{300};
constexpr std::int64_t kHistMinNs{1LL};
constexpr std::int64_t kHistMaxNs{1'000'000'000LL};
constexpr int kHistSigFigs{3};

/// 56-byte POD payload exercising Seqlock::SingleLineStorage.
struct alignas(8) Payload56
{
    std::array<std::uint64_t, 7> words{};
};
static_assert(sizeof(Payload56) == 56, "Payload56 must be 56 bytes");
static_assert(std::is_trivially_copyable_v<Payload56>, "Payload56 must be trivially copyable");

/// 64-byte POD payload exercising Seqlock::SplitLineStorage.
struct alignas(64) Payload64
{
    std::array<std::uint64_t, 8> words{};
};
static_assert(sizeof(Payload64) == 64, "Payload64 must be 64 bytes");
static_assert(std::is_trivially_copyable_v<Payload64>, "Payload64 must be trivially copyable");

template <typename Payload>
[[nodiscard]] inline Payload make_payload(std::uint64_t seq) noexcept
{
    Payload p{};
    for (std::size_t i{0uz}; i < p.words.size(); ++i)
    {
        p.words[i] = seq + static_cast<std::uint64_t>(i);
    }
    return p;
}

template <typename Payload>
inline void verify_snapshot_or_abort(const Payload& p, std::string_view label) noexcept
{
    const std::uint64_t base{p.words[0]};
    if (base == 0ULL)
    {
        std::fprintf(stderr,
                     "[%.*s] Uninitialized snapshot read (words[0]==0)\n",
                     static_cast<int>(label.size()),
                     label.data());
        std::fflush(stdout);
        std::fflush(stderr);
        std::abort();
    }
    for (std::size_t i{1uz}; i < p.words.size(); ++i)
    {
        if (p.words[i] != base + static_cast<std::uint64_t>(i))
        {
            std::fprintf(stderr,
                         "[%.*s] TORN READ detected: words[0]=%llu words[%zu]=%llu (expected %llu)\n",
                         static_cast<int>(label.size()),
                         label.data(),
                         static_cast<unsigned long long>(base),
                         i,
                         static_cast<unsigned long long>(p.words[i]),
                         static_cast<unsigned long long>(base + static_cast<std::uint64_t>(i)));
            std::fflush(stdout);
            std::fflush(stderr);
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

struct CorePlan
{
    std::array<std::uint32_t, 3> cores{0, 0, 0};
    bool fallback_2c{false};
    bool fallback_3c{false};
};

/// Selects up to 3 distinct non-Core-0 physical cores via `detect_cpu_topology()`,
/// falling back gracefully to `core_idx % std::max(1u, hardware_concurrency())`.
[[nodiscard]] inline CorePlan select_three_physical_cores()
{
    const auto topo{octulip::core::detect_cpu_topology()};
    std::vector<std::uint32_t> candidates;
    candidates.reserve(topo.worker_order.size());

    // Prefer non-Core-0 P-cores first, then remaining non-Core-0 physical cores.
    const std::size_t e_count{std::min<std::size_t>(topo.e_core_count, topo.worker_order.size())};
    for (std::size_t i{e_count}; i < topo.worker_order.size(); ++i)
    {
        const std::uint32_t c{topo.worker_order[i]};
        if (c != 0U && std::ranges::find(candidates, c) == candidates.end())
        {
            candidates.push_back(c);
        }
    }
    for (std::size_t i{0uz}; i < e_count; ++i)
    {
        const std::uint32_t c{topo.worker_order[i]};
        if (c != 0U && std::ranges::find(candidates, c) == candidates.end())
        {
            candidates.push_back(c);
        }
    }

    const std::uint32_t hw{std::max<std::uint32_t>(1U, std::thread::hardware_concurrency())};
    CorePlan plan{};
    if (candidates.size() >= 3uz)
    {
        plan.cores = {candidates[0], candidates[1], candidates[2]};
        return plan;
    }
    if (candidates.size() == 2uz)
    {
        plan.cores = {candidates[0], candidates[1], 3U % hw};
        plan.fallback_3c = true;
        return plan;
    }
    plan.cores = {1U % hw, 2U % hw, 3U % hw};
    plan.fallback_2c = true;
    plan.fallback_3c = true;
    return plan;
}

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

    void merge_from(const HdrHistogram& other) noexcept
    {
        (void)hdr_add(hist_.get(), other.hist_.get());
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

template <typename Payload>
class SeqlockAdapter
{
public:
    explicit SeqlockAdapter(const Payload& init) noexcept
        : lock_{init}
    {
    }

    void publish(const Payload& v) noexcept
    {
        lock_.publish(v);
    }

    [[nodiscard]] Payload read() const noexcept
    {
        return lock_.read();
    }

private:
    octulip::telemetry::Seqlock<Payload> lock_;
};

template <typename Payload>
class MutexAdapter
{
public:
    explicit MutexAdapter(const Payload& init)
        : data_{init}
    {
    }

    void publish(const Payload& v)
    {
        std::scoped_lock guard{mu_};
        data_ = v;
    }

    [[nodiscard]] Payload read() const
    {
        std::scoped_lock guard{mu_};
        return data_;
    }

private:
    mutable std::mutex mu_{};
    alignas(64) Payload data_;
};

#if defined(_WIN32)
// On Windows MinGW/UCRT64, winpthreads pthread_rwlock (wrapped by libstdc++ std::shared_mutex)
// exhibits torn reads under tight 1W-1R contention; use native Win32 SRWLOCK (MSVC's backend).
template <typename Payload>
class SharedMutexAdapter
{
public:
    explicit SharedMutexAdapter(const Payload& init) noexcept
        : data_{init}
    {
        ::InitializeSRWLock(&rwlock_);
    }

    void publish(const Payload& v) noexcept
    {
        const ExclusiveGuard guard{rwlock_};
        data_ = v;
    }

    [[nodiscard]] Payload read() const noexcept
    {
        const SharedGuard guard{rwlock_};
        return data_;
    }

private:
    struct ExclusiveGuard
    {
        SRWLOCK& lock;
        explicit ExclusiveGuard(SRWLOCK& l) noexcept
            : lock{l}
        {
            ::AcquireSRWLockExclusive(&lock);
        }
        ~ExclusiveGuard()
        {
            ::ReleaseSRWLockExclusive(&lock);
        }
        ExclusiveGuard(const ExclusiveGuard&) = delete;
        ExclusiveGuard& operator=(const ExclusiveGuard&) = delete;
    };

    struct SharedGuard
    {
        SRWLOCK& lock;
        explicit SharedGuard(SRWLOCK& l) noexcept
            : lock{l}
        {
            ::AcquireSRWLockShared(&lock);
        }
        ~SharedGuard()
        {
            ::ReleaseSRWLockShared(&lock);
        }
        SharedGuard(const SharedGuard&) = delete;
        SharedGuard& operator=(const SharedGuard&) = delete;
    };

    mutable SRWLOCK rwlock_{};
    alignas(64) Payload data_;
};

constexpr std::string_view kRwLockLabel{"Win32 SRWLOCK"};
#else
template <typename Payload>
class SharedMutexAdapter
{
public:
    explicit SharedMutexAdapter(const Payload& init)
        : data_{init}
    {
    }

    void publish(const Payload& v)
    {
        std::unique_lock guard{mu_};
        data_ = v;
    }

    [[nodiscard]] Payload read() const
    {
        std::shared_lock guard{mu_};
        return data_;
    }

private:
    mutable std::shared_mutex mu_{};
    alignas(64) Payload data_;
};

constexpr std::string_view kRwLockLabel{"std::shared_mutex"};
#endif

struct LatencySummary
{
    std::int64_t p50_ns{0};
    std::int64_t p99_ns{0};
    std::int64_t p99_9_ns{0};
    std::int64_t p99_99_ns{0};
    std::int64_t max_ns{0};
    std::uint64_t ops{0};
    double mops{0.0};
};

struct SeqlockBenchResult
{
    LatencySummary writer{};
    LatencySummary reader{};
};

[[nodiscard]] inline LatencySummary summarize_hist(
    const HdrHistogram& h,
    std::uint64_t ops,
    double elapsed_s) noexcept
{
    LatencySummary out{};
    out.p50_ns = h.percentile(50.0);
    out.p99_ns = h.percentile(99.0);
    out.p99_9_ns = h.percentile(99.9);
    out.p99_99_ns = h.percentile(99.99);
    out.max_ns = h.max();
    out.ops = ops;
    out.mops = (elapsed_s > 0.0) ? (static_cast<double>(ops) / (elapsed_s * 1e6)) : 0.0;
    return out;
}

template <typename Adapter, typename Payload>
[[nodiscard]] SeqlockBenchResult run_seqlock_case(
    std::string_view label,
    std::size_t num_readers,
    const CorePlan& plan,
    double ns_per_tick)
{
    Adapter shared{make_payload<Payload>(1ULL)};

    // Phase: 0 = warmup, 1 = measure, 2 = stop.
    std::atomic<int> phase{0};
    std::latch ready_latch{static_cast<std::ptrdiff_t>(1uz + num_readers)};

    HdrHistogram writer_hist{};
    std::uint64_t writer_ops{0ULL};

    std::vector<HdrHistogram> reader_hists(num_readers);
    std::vector<std::uint64_t> reader_ops(num_readers, 0ULL);

    std::vector<std::jthread> threads;
    threads.reserve(1uz + num_readers);

    // Writer thread
    threads.emplace_back([&]() {
        (void)pin_current_thread(plan.cores[0]);
        ready_latch.arrive_and_wait();

        std::uint64_t seq{2ULL};
        while (phase.load(std::memory_order_acquire) == 0)
        {
            const Payload p{make_payload<Payload>(seq++)};
            shared.publish(p);
        }

        while (phase.load(std::memory_order_acquire) == 1)
        {
            const Payload p{make_payload<Payload>(seq++)};
            const std::uint64_t t0{read_timestamp()};
            shared.publish(p);
            const std::uint64_t t1{read_timestamp()};

            const double ns{(t1 > t0) ? (static_cast<double>(t1 - t0) * ns_per_tick) : 1.0};
            writer_hist.record_ns(static_cast<std::int64_t>(std::llround(ns)));
            ++writer_ops;
        }
    });

    // Reader threads
    for (std::size_t r{0uz}; r < num_readers; ++r)
    {
        threads.emplace_back([&, r]() {
            (void)pin_current_thread(plan.cores[1uz + r]);
            ready_latch.arrive_and_wait();

            while (phase.load(std::memory_order_acquire) == 0)
            {
                const Payload snap{shared.read()};
                verify_snapshot_or_abort(snap, label);
            }

            auto& local_hist{reader_hists[r]};
            std::uint64_t local_ops{0ULL};
            while (phase.load(std::memory_order_acquire) == 1)
            {
                const std::uint64_t t0{read_timestamp()};
                const Payload snap{shared.read()};
                const std::uint64_t t1{read_timestamp()};
                verify_snapshot_or_abort(snap, label);

                const double ns{(t1 > t0) ? (static_cast<double>(t1 - t0) * ns_per_tick) : 1.0};
                local_hist.record_ns(static_cast<std::int64_t>(std::llround(ns)));
                ++local_ops;
            }
            reader_ops[r] = local_ops;
        });
    }

    ready_latch.wait();
    std::this_thread::sleep_for(std::chrono::milliseconds(kWarmupMs));

    const auto measure_t0{std::chrono::steady_clock::now()};
    phase.store(1, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(kMeasureMs));
    phase.store(2, std::memory_order_release);
    const auto measure_t1{std::chrono::steady_clock::now()};

    threads.clear();

    const double elapsed_s{std::chrono::duration<double>(measure_t1 - measure_t0).count()};

    HdrHistogram merged_readers{};
    std::uint64_t total_reader_ops{0ULL};
    for (std::size_t r{0uz}; r < num_readers; ++r)
    {
        merged_readers.merge_from(reader_hists[r]);
        total_reader_ops += reader_ops[r];
    }

    return SeqlockBenchResult{
        summarize_hist(writer_hist, writer_ops, elapsed_s),
        summarize_hist(merged_readers, total_reader_ops, elapsed_s)};
}

void print_case(
    std::string_view primitive,
    std::size_t payload_bytes,
    std::string_view topology_label,
    const SeqlockBenchResult& res)
{
    std::printf(
        "%-18.*s | %2zuB | %-5.*s | W: p50=%5lld p99=%6lld p99.9=%7lld p99.99=%8lld max=%9lld ns (%6.2f Mops/s, %llu ops)\n",
        static_cast<int>(primitive.size()),
        primitive.data(),
        payload_bytes,
        static_cast<int>(topology_label.size()),
        topology_label.data(),
        static_cast<long long>(res.writer.p50_ns),
        static_cast<long long>(res.writer.p99_ns),
        static_cast<long long>(res.writer.p99_9_ns),
        static_cast<long long>(res.writer.p99_99_ns),
        static_cast<long long>(res.writer.max_ns),
        res.writer.mops,
        static_cast<unsigned long long>(res.writer.ops));
    std::printf(
        "%-18s | %2s  | %-5s | R: p50=%5lld p99=%6lld p99.9=%7lld p99.99=%8lld max=%9lld ns (%6.2f Mops/s, %llu ops, 0 torn)\n",
        "",
        "",
        "",
        static_cast<long long>(res.reader.p50_ns),
        static_cast<long long>(res.reader.p99_ns),
        static_cast<long long>(res.reader.p99_9_ns),
        static_cast<long long>(res.reader.p99_99_ns),
        static_cast<long long>(res.reader.max_ns),
        res.reader.mops,
        static_cast<unsigned long long>(res.reader.ops));
}

template <typename Payload>
void run_payload_group(
    std::size_t payload_bytes,
    const CorePlan& plan,
    double ns_per_tick)
{
    for (const std::size_t num_readers : {1uz, 2uz})
    {
        const std::string_view topo_label{(num_readers == 1uz) ? "1W-1R" : "1W-2R"};

        const auto seqlock_res{run_seqlock_case<SeqlockAdapter<Payload>, Payload>(
            "Seqlock", num_readers, plan, ns_per_tick)};
        print_case("octulip::Seqlock", payload_bytes, topo_label, seqlock_res);

        const auto mutex_res{run_seqlock_case<MutexAdapter<Payload>, Payload>(
            "std::mutex", num_readers, plan, ns_per_tick)};
        print_case("std::mutex", payload_bytes, topo_label, mutex_res);

        const auto shared_res{run_seqlock_case<SharedMutexAdapter<Payload>, Payload>(
            kRwLockLabel, num_readers, plan, ns_per_tick)};
        print_case(kRwLockLabel, payload_bytes, topo_label, shared_res);

        std::printf("----------------------------------------------------------------------------------------------------------------------------------------\n");
    }
}

} // namespace

int main()
{
    const CorePlan plan{select_three_physical_cores()};
    const double ns_per_tick{calibrate_ns_per_tick(100)};

    std::printf("========================================================================================================================================\n");
    std::printf("Octulip H3 Microbenchmark: Seqlock vs std::mutex vs %.*s (HdrHistogram_c sig_figs=3)\n",
                static_cast<int>(kRwLockLabel.size()),
                kRwLockLabel.data());
    std::printf("Pinned cores: W=%u, R1=%u (%s), R2=%u (%s) | warmup=%d ms | measure=%d ms | ns/tick=%.4f\n",
                plan.cores[0],
                plan.cores[1],
                plan.fallback_2c ? "fallback" : "phys",
                plan.cores[2],
                plan.fallback_3c ? "fallback" : "phys",
                kWarmupMs,
                kMeasureMs,
                ns_per_tick);
    std::printf("----------------------------------------------------------------------------------------------------------------------------------------\n");

    run_payload_group<Payload56>(sizeof(Payload56), plan, ns_per_tick);
    run_payload_group<Payload64>(sizeof(Payload64), plan, ns_per_tick);

    std::printf("========================================================================================================================================\n");
    return 0;
}
