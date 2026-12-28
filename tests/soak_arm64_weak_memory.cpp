// ============================================================================
// tests/soak_arm64_weak_memory.cpp
//
// Standalone multi-stage weak-memory soak suite for ARM64 (ubuntu-24.04-arm)
// and x86-64 stress verification. No GTest / no DuckDB runtime dependency.
//
// Stages (each runs for --seconds=N, default 15):
//   1. Seqlock<Payload64>           (1W-3R): torn-read & monotonicity checks
//   2. SpscRing<TelemetrySample>    (1P-1C): strict FIFO & payload integrity
//   3. ReorderBuffer<64>            (3P-1C): out-of-order CAS & in-order commit
//   4. WorkStealingRuntime          (2P-4W): Chase-Lev zero-loss/zero-dup waves
//
// Usage:
//   ./soak_arm64_weak_memory [--seconds=30]
// ============================================================================

#include "core/work_stealing_runtime.h"
#include "include/telemetry/seqlock.hpp"
#include "protocol/reorder_buffer.hpp"
#include "storage/duckdb_telemetry_bridge.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

[[noreturn]] void fail_msg(const char* stage, const char* reason, uint64_t a = 0, uint64_t b = 0) {
    std::fprintf(stderr, "[FAIL] %s: %s (a=%llu, b=%llu)\n",
                 stage,
                 reason,
                 static_cast<unsigned long long>(a),
                 static_cast<unsigned long long>(b));
    std::fflush(stderr);
    std::abort();
}

int parse_seconds(int argc, char** argv) {
    int seconds = 15;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--seconds=", 10) == 0) {
            const int v = std::atoi(argv[i] + 10);
            if (v >= 1) {
                seconds = v;
            }
        }
    }
    return seconds;
}

inline uint64_t mix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

// ----------------------------------------------------------------------------
// Stage 1: Seqlock<Payload64> (1W-3R)
// ----------------------------------------------------------------------------
struct alignas(64) Payload64 {
    uint64_t seq{0};
    uint64_t v1{0};
    uint64_t v2{0};
    uint64_t v3{0};
    uint64_t v4{0};
    uint64_t v5{0};
    uint64_t v6{0};
    uint64_t checksum{0};
};
static_assert(sizeof(Payload64) == 64, "Payload64 must be 64 bytes");
static_assert(std::is_trivially_copyable_v<Payload64>);

Payload64 make_payload(uint64_t seq) noexcept {
    Payload64 p{};
    p.seq = seq;
    p.v1 = mix64(seq + 1);
    p.v2 = mix64(seq + 2);
    p.v3 = mix64(seq + 3);
    p.v4 = mix64(seq + 4);
    p.v5 = mix64(seq + 5);
    p.v6 = mix64(seq + 6);
    p.checksum = p.seq ^ p.v1 ^ p.v2 ^ p.v3 ^ p.v4 ^ p.v5 ^ p.v6;
    return p;
}

bool verify_payload(const Payload64& p) noexcept {
    const uint64_t expected_chk = p.seq ^ p.v1 ^ p.v2 ^ p.v3 ^ p.v4 ^ p.v5 ^ p.v6;
    if (p.checksum != expected_chk) return false;
    if (p.v1 != mix64(p.seq + 1)) return false;
    if (p.v2 != mix64(p.seq + 2)) return false;
    if (p.v3 != mix64(p.seq + 3)) return false;
    if (p.v4 != mix64(p.seq + 4)) return false;
    if (p.v5 != mix64(p.seq + 5)) return false;
    if (p.v6 != mix64(p.seq + 6)) return false;
    return true;
}

void run_stage1_seqlock(int seconds) {
    constexpr const char* kName = "Stage1_Seqlock_1W3R";
    octulip::telemetry::Seqlock<Payload64> lock(make_payload(0));

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> writes{0};
    std::array<std::atomic<uint64_t>, 3> reads{};
    std::array<std::atomic<uint64_t>, 3> try_misses{};

    const auto t0 = Clock::now();
    const auto deadline = t0 + std::chrono::seconds(seconds);

    std::jthread writer([&]() {
        uint64_t seq = 1;
        while (!stop.load(std::memory_order_relaxed)) {
            lock.publish(make_payload(seq));
            ++seq;
            if ((seq & 0x3FFULL) == 0ULL) {
                writes.store(seq - 1, std::memory_order_relaxed);
            }
        }
        writes.store(seq - 1, std::memory_order_release);
    });

    std::array<std::jthread, 3> readers;
    for (size_t r = 0; r < readers.size(); ++r) {
        readers[r] = std::jthread([&, r]() {
            uint64_t prev_seq = 0;
            uint64_t ok_reads = 0;
            uint64_t misses = 0;
            uint64_t iter = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                Payload64 out{};
                if ((iter & 1ULL) == 0ULL) {
                    if (!lock.try_read(out)) {
                        ++misses;
                        ++iter;
                        continue;
                    }
                } else {
                    out = lock.read();
                }
                ++iter;
                if (!verify_payload(out)) {
                    fail_msg(kName, "torn or corrupted payload detected", out.seq, prev_seq);
                }
                if (out.seq < prev_seq) {
                    fail_msg(kName, "non-monotonic sequence detected", out.seq, prev_seq);
                }
                prev_seq = out.seq;
                ++ok_reads;
            }
            reads[r].store(ok_reads, std::memory_order_release);
            try_misses[r].store(misses, std::memory_order_release);
        });
    }

    while (Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    stop.store(true, std::memory_order_release);

    writer.join();
    for (auto& rt : readers) rt.join();

    const double elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
    const uint64_t total_writes = writes.load(std::memory_order_acquire);
    const uint64_t total_reads = reads[0].load(std::memory_order_acquire) +
                                 reads[1].load(std::memory_order_acquire) +
                                 reads[2].load(std::memory_order_acquire);
    const uint64_t total_misses = try_misses[0].load(std::memory_order_acquire) +
                                  try_misses[1].load(std::memory_order_acquire) +
                                  try_misses[2].load(std::memory_order_acquire);

    if (total_writes == 0 || total_reads == 0) {
        fail_msg(kName, "zero progress detected", total_writes, total_reads);
    }

    std::printf("[PASS] %s | %.2fs | writes=%llu (%.2f M/s) | reads=%llu (%.2f M/s) | try_misses=%llu\n",
                kName,
                elapsed,
                static_cast<unsigned long long>(total_writes),
                (static_cast<double>(total_writes) / elapsed) / 1e6,
                static_cast<unsigned long long>(total_reads),
                (static_cast<double>(total_reads) / elapsed) / 1e6,
                static_cast<unsigned long long>(total_misses));
    std::fflush(stdout);
}

// ----------------------------------------------------------------------------
// Stage 2: SpscRing<TelemetrySample> (1P-1C)
// ----------------------------------------------------------------------------
void run_stage2_spsc(int seconds) {
    constexpr const char* kName = "Stage2_SpscRing_1P1C";
    using octulip::storage::SpscRing;
    using octulip::storage::TelemetrySample;

    SpscRing<TelemetrySample> ring(4096);
    std::atomic<bool> stop{false};
    std::atomic<bool> producer_done{false};
    std::atomic<uint64_t> pushed{0};
    std::atomic<uint64_t> popped{0};

    const auto t0 = Clock::now();
    const auto deadline = t0 + std::chrono::seconds(seconds);

    std::jthread producer([&]() {
        uint64_t seq = 1;
        auto last_progress = Clock::now();
        while (!stop.load(std::memory_order_relaxed)) {
            TelemetrySample s{};
            s.timestamp_ns = seq;
            s.tasks_executed = seq * 0x9E3779B97F4A7C15ULL;
            s.supervisor_active_bytes = ~seq;
            s.bandit_arm = static_cast<int32_t>(seq ^ 0x5A5A5A5AULL);

            if (ring.push(s)) {
                ++seq;
                last_progress = Clock::now();
            } else {
                octulip::core::cpu_relax();
                if (Clock::now() - last_progress > std::chrono::seconds(5)) {
                    fail_msg(kName, "producer stalled for >5s", seq, 0);
                }
            }
        }
        pushed.store(seq - 1, std::memory_order_release);
        producer_done.store(true, std::memory_order_release);
    });

    std::jthread consumer([&]() {
        uint64_t expected_seq = 1;
        auto last_progress = Clock::now();
        for (;;) {
            TelemetrySample s{};
            if (ring.pop(s)) {
                if (s.timestamp_ns != expected_seq) {
                    fail_msg(kName, "sequence mismatch", s.timestamp_ns, expected_seq);
                }
                if (s.tasks_executed != expected_seq * 0x9E3779B97F4A7C15ULL) {
                    fail_msg(kName, "tasks_executed corrupted", s.tasks_executed, expected_seq);
                }
                if (s.supervisor_active_bytes != ~expected_seq) {
                    fail_msg(kName, "supervisor_active_bytes corrupted", s.supervisor_active_bytes, expected_seq);
                }
                if (s.bandit_arm != static_cast<int32_t>(expected_seq ^ 0x5A5A5A5AULL)) {
                    fail_msg(kName, "bandit_arm corrupted", static_cast<uint64_t>(static_cast<uint32_t>(s.bandit_arm)), expected_seq);
                }
                ++expected_seq;
                last_progress = Clock::now();
            } else if (producer_done.load(std::memory_order_acquire) && ring.empty()) {
                break;
            } else {
                octulip::core::cpu_relax();
                if (Clock::now() - last_progress > std::chrono::seconds(5)) {
                    fail_msg(kName, "consumer stalled for >5s", expected_seq, 0);
                }
            }
        }
        popped.store(expected_seq - 1, std::memory_order_release);
    });

    while (Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    stop.store(true, std::memory_order_release);

    producer.join();
    consumer.join();

    const double elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
    const uint64_t total_pushed = pushed.load(std::memory_order_acquire);
    const uint64_t total_popped = popped.load(std::memory_order_acquire);
    if (total_pushed == 0 || total_pushed != total_popped) {
        fail_msg(kName, "push/pop count mismatch", total_pushed, total_popped);
    }

    std::printf("[PASS] %s | %.2fs | msgs=%llu (%.2f M/s)\n",
                kName,
                elapsed,
                static_cast<unsigned long long>(total_popped),
                (static_cast<double>(total_popped) / elapsed) / 1e6);
    std::fflush(stdout);
}

// ----------------------------------------------------------------------------
// Stage 3: ReorderBuffer<64> (3P-1C Out-of-Order)
// ----------------------------------------------------------------------------
void run_stage3_reorder_buffer(int seconds) {
    constexpr const char* kName = "Stage3_ReorderBuffer_3P1C";
    constexpr uint32_t kWaveSize = 4096;

    octulip::protocol::ReorderBuffer<64> rb{};
    std::atomic<uint64_t> active_wave{0};
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> producers_done{0};

    const auto t0 = Clock::now();
    const auto deadline = t0 + std::chrono::seconds(seconds);

    std::array<std::jthread, 3> producers;
    for (uint32_t p = 0; p < 3; ++p) {
        producers[p] = std::jthread([&, p]() {
            uint64_t local_wave = 0;
            for (;;) {
                uint64_t target = 0;
                for (;;) {
                    if (stop.load(std::memory_order_acquire)) {
                        return;
                    }
                    target = active_wave.load(std::memory_order_acquire);
                    if (target > local_wave) {
                        break;
                    }
                    octulip::core::cpu_relax();
                }
                local_wave = target;

                const uint32_t base = static_cast<uint32_t>((local_wave - 1) * kWaveSize);
                const uint32_t end = base + kWaveSize;
                auto last_progress = Clock::now();

                for (uint32_t seq = base + 1; seq <= end; ++seq) {
                    if ((seq % 3u) != p) {
                        continue;
                    }
                    octulip::security::SecureCacheCell cell{};
                    cell.header.sequence_id = seq;
                    cell.payload.u64[0] = seq;
                    cell.payload.u64[1] = static_cast<uint64_t>(seq) * 0xBF58476D1CE4E5B9ULL;
                    cell.payload.u64[2] = ~static_cast<uint64_t>(seq);

                    while (!rb.receive_packet(cell)) {
                        octulip::core::cpu_relax();
                        if (Clock::now() - last_progress > std::chrono::seconds(5)) {
                            fail_msg(kName, "producer stalled for >5s", seq, p);
                        }
                    }
                    last_progress = Clock::now();
                }
                producers_done.fetch_add(1, std::memory_order_release);
            }
        });
    }

    uint64_t waves = 0;
    uint64_t total_committed = 0;

    do {
        ++waves;
        producers_done.store(0, std::memory_order_relaxed);
        active_wave.store(waves, std::memory_order_release);

        const uint32_t base = static_cast<uint32_t>((waves - 1) * kWaveSize);
        const uint32_t end = base + kWaveSize;
        auto last_progress = Clock::now();

        for (uint32_t expected = base + 1; expected <= end; ++expected) {
            for (;;) {
                auto opt = rb.commit_next();
                if (opt.has_value()) {
                    const auto& cell = *opt;
                    if (cell.header.sequence_id != expected) {
                        fail_msg(kName, "out-of-order header seq", cell.header.sequence_id, expected);
                    }
                    if (cell.payload.u64[0] != expected ||
                        cell.payload.u64[1] != static_cast<uint64_t>(expected) * 0xBF58476D1CE4E5B9ULL ||
                        cell.payload.u64[2] != ~static_cast<uint64_t>(expected)) {
                        fail_msg(kName, "corrupted cell payload", cell.payload.u64[0], expected);
                    }
                    ++total_committed;
                    last_progress = Clock::now();
                    break;
                }
                octulip::core::cpu_relax();
                if (Clock::now() - last_progress > std::chrono::seconds(5)) {
                    fail_msg(kName, "consumer stalled for >5s", expected, waves);
                }
            }
        }

        while (producers_done.load(std::memory_order_acquire) < 3) {
            octulip::core::cpu_relax();
        }
    } while (Clock::now() < deadline);

    stop.store(true, std::memory_order_release);
    for (auto& pt : producers) pt.join();

    const double elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
    if (total_committed == 0) {
        fail_msg(kName, "zero packets committed", 0, 0);
    }

    std::printf("[PASS] %s | %.2fs | waves=%llu | committed=%llu (%.2f M/s)\n",
                kName,
                elapsed,
                static_cast<unsigned long long>(waves),
                static_cast<unsigned long long>(total_committed),
                (static_cast<double>(total_committed) / elapsed) / 1e6);
    std::fflush(stdout);
}

// ----------------------------------------------------------------------------
// Stage 4: WorkStealingRuntime (2P-4W Chase-Lev Stealing)
// ----------------------------------------------------------------------------
struct WsWaveState {
    static constexpr uint32_t kWaveTasks = 4096;
    std::array<std::atomic<uint32_t>, kWaveTasks> slots{};
    std::atomic<uint32_t> done{0};
};

struct WsTaskArg {
    WsWaveState* wave{nullptr};
    uint32_t idx{0};
};

void ws_soak_task(void* raw_arg, uint32_t /*worker_id*/) {
    auto* a = static_cast<WsTaskArg*>(raw_arg);
    const uint32_t prev = a->wave->slots[a->idx].fetch_add(1, std::memory_order_acq_rel);
    if (prev != 0) {
        fail_msg("Stage4_WorkStealing_2P4W", "duplicate task execution", a->idx, prev);
    }
    a->wave->done.fetch_add(1, std::memory_order_release);
}

bool run_stage4_work_stealing(int seconds) {
    constexpr const char* kName = "Stage4_WorkStealing_2P4W";
    constexpr uint32_t kWaveTasks = WsWaveState::kWaveTasks;

    octulip::core::WorkStealingRuntime rt(
        4,
        /*pin_cores=*/false,
        16384,
        octulip::core::IdlePolicy::Adaptive,
        /*boost_worker_priority=*/false);
    rt.start();

    WsWaveState wave_state{};
    std::array<WsTaskArg, kWaveTasks> args{};
    for (uint32_t i = 0; i < kWaveTasks; ++i) {
        args[i].wave = &wave_state;
        args[i].idx = i;
    }

    const auto t0 = Clock::now();
    const auto deadline = t0 + std::chrono::seconds(seconds);

    uint64_t waves = 0;
    uint64_t total_tasks = 0;
    uint64_t premature_wait_idle = 0;

    do {
        ++waves;
        wave_state.done.store(0, std::memory_order_relaxed);
        for (uint32_t i = 0; i < kWaveTasks; ++i) {
            wave_state.slots[i].store(0, std::memory_order_relaxed);
        }

        {
            std::jthread p0([&]() {
                for (uint32_t i = 0; i < kWaveTasks / 2; ++i) {
                    octulip::core::OctulipTask t{&ws_soak_task, &args[i], i};
                    rt.submit(t, octulip::core::WorkStealingRuntime::kRoundRobin);
                }
            });
            std::jthread p1([&]() {
                for (uint32_t i = kWaveTasks / 2; i < kWaveTasks; ++i) {
                    octulip::core::OctulipTask t{&ws_soak_task, &args[i], i};
                    rt.submit(t, octulip::core::WorkStealingRuntime::kRoundRobin);
                }
            });
        }

        if (!rt.wait_idle(5'000'000'000ULL)) {
            fail_msg(kName, "wait_idle timed out after 5s", waves, wave_state.done.load(std::memory_order_acquire));
        }

        uint32_t completed = wave_state.done.load(std::memory_order_acquire);
        if (completed < kWaveTasks) {
            ++premature_wait_idle;
            const auto grace_deadline = Clock::now() + std::chrono::seconds(5);
            while (completed < kWaveTasks && Clock::now() < grace_deadline) {
                octulip::core::cpu_relax();
                completed = wave_state.done.load(std::memory_order_acquire);
            }
            if (completed < kWaveTasks) {
                fail_msg(kName, "genuinely lost tasks after wait_idle + 5s", completed, kWaveTasks);
            }
        }

        for (uint32_t i = 0; i < kWaveTasks; ++i) {
            const uint32_t c = wave_state.slots[i].load(std::memory_order_acquire);
            if (c != 1) {
                fail_msg(kName, "slot execution count != 1", i, c);
            }
        }
        total_tasks += kWaveTasks;
    } while (Clock::now() < deadline);

    const auto stats = rt.get_stats();
    rt.stop();

    const double elapsed = std::chrono::duration<double>(Clock::now() - t0).count();
    if (premature_wait_idle > 0) {
        std::printf("[FAIL] %s | %.2fs | waves=%llu | tasks=%llu (%.2f M/s) | executed=%llu | stolen=%llu | failed_steals=%llu | premature_wait_idle=%llu\n",
                    kName,
                    elapsed,
                    static_cast<unsigned long long>(waves),
                    static_cast<unsigned long long>(total_tasks),
                    (static_cast<double>(total_tasks) / elapsed) / 1e6,
                    static_cast<unsigned long long>(stats.total_tasks_executed),
                    static_cast<unsigned long long>(stats.total_tasks_stolen),
                    static_cast<unsigned long long>(stats.failed_steal_attempts),
                    static_cast<unsigned long long>(premature_wait_idle));
        std::printf("[FAIL] %s: wait_idle() returned prematurely %llu times across %llu waves\n",
                    kName,
                    static_cast<unsigned long long>(premature_wait_idle),
                    static_cast<unsigned long long>(waves));
        std::fflush(stdout);
        return false;
    }

    std::printf("[PASS] %s | %.2fs | waves=%llu | tasks=%llu (%.2f M/s) | executed=%llu | stolen=%llu | failed_steals=%llu | premature_wait_idle=0\n",
                kName,
                elapsed,
                static_cast<unsigned long long>(waves),
                static_cast<unsigned long long>(total_tasks),
                (static_cast<double>(total_tasks) / elapsed) / 1e6,
                static_cast<unsigned long long>(stats.total_tasks_executed),
                static_cast<unsigned long long>(stats.total_tasks_stolen),
                static_cast<unsigned long long>(stats.failed_steal_attempts));
    std::fflush(stdout);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const int seconds = parse_seconds(argc, argv);
    std::printf("=== Octulip ARM64 Weak-Memory Soak Suite (--seconds=%d per stage) ===\n", seconds);
    std::fflush(stdout);

    run_stage1_seqlock(seconds);
    run_stage2_spsc(seconds);
    run_stage3_reorder_buffer(seconds);
    const bool stage4_ok = run_stage4_work_stealing(seconds);

    if (!stage4_ok) {
        std::printf("=== SOAK COMPLETED WITH FAILURES (Stage4 premature_wait_idle detected) ===\n");
        std::fflush(stdout);
        return 1;
    }

    std::printf("=== ALL 4 ARM64 WEAK-MEMORY SOAK STAGES PASSED ===\n");
    std::fflush(stdout);
    return 0;
}
