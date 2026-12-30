#include "runtime/core_runtime_engine.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

namespace {

template <typename Pred>
bool wait_until(Pred pred, int timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return pred();
}

int run_extended_branch_tests() {
    using namespace octulip::runtime;
    using namespace octulip;

    int failures = 0;
    auto expect = [&failures](bool cond, const char* msg) -> bool {
        if (!cond) {
            std::cerr << "HATA: " << msg << '\n';
            ++failures;
        }
        return cond;
    };

    // 1. Uninitialized engine guards
    {
        CoreRuntimeEngine uninit;
        uninit.shutdown();
        core::OctulipTask task{};
        task.fn = [](void*, uint32_t) {};
        uninit.submit(task);
        uninit.record_epoch_telemetry(1.0f, 1);
        expect(!uninit.inspect_and_defend_pool(core::POOL_COUNT, true),
               "inspect invalid pool id");
        expect(!uninit.heal_pool(core::POOL_COUNT), "heal invalid pool id");
        expect(!uninit.is_pool_quarantined(core::POOL_COUNT),
               "is_pool_quarantined invalid pool id");
        expect(uninit.route_optimal_pool(core::POOL_COUNT) == 0,
               "route invalid pool id");
    }

    // 2. Arena allocation failure
    {
        CoreEngineConfig cfg;
        cfg.initial_slab_banks_per_pool = (size_t{1} << 40);
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        CoreRuntimeEngine engine(cfg);
        expect(!engine.initialize(), "huge arena allocation must fail");
        engine.shutdown();
    }

    // 3. Invalid DuckDB configuration fails initialize after runtime start
    {
        CoreEngineConfig cfg;
        cfg.initial_slab_banks_per_pool = 1;
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        cfg.requested_workers = 1;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.memory_limit = "NOT_A_VALID_MEMORY_LIMIT";
        cfg.duckdb.duckdb_threads = 1;
        cfg.duckdb.ring_capacity = 8;
        CoreRuntimeEngine engine(cfg);
        expect(!engine.initialize(), "invalid duckdb memory_limit must fail initialize");
        engine.shutdown();
    }

    // 4. Normal engine: init permutations, inspect/heal branches, null actual_pool_out
    {
        const auto topo = core::detect_cpu_topology();
        size_t hot_cores = topo.worker_order.size();
        if (hot_cores > 2) --hot_cores;

        CoreEngineConfig cfg;
        cfg.requested_workers = static_cast<uint32_t>(hot_cores + 1);
        cfg.initial_slab_banks_per_pool = 2;
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.memory_limit = "64MB";
        cfg.duckdb.duckdb_threads = 1;
        cfg.duckdb.cold_core_id = 0;
        cfg.duckdb.ring_capacity = 16;
        cfg.duckdb.flush_batch_size = 4;
        cfg.duckdb.idle_sleep_ms = 1;

        CoreRuntimeEngine engine(cfg);
        expect(engine.initialize(), "extended engine initialize");
        expect(engine.initialize(), "second initialize returns true");
        expect(!engine.is_pool_quarantined(core::POOL_COUNT),
               "invalid is_pool_quarantined");
        expect(engine.route_optimal_pool(core::POOL_COUNT) == 0,
               "invalid route_optimal_pool");
        expect(!engine.inspect_and_defend_pool(core::POOL_COUNT, true),
               "invalid inspect_and_defend_pool");
        expect(!engine.heal_pool(core::POOL_COUNT), "invalid heal_pool");

        expect(!engine.inspect_and_defend_pool(0, false),
               "clean inspect while orbiting returns false");
        expect(engine.inspect_and_defend_pool(0, true), "quarantine pool 0");
        expect(!engine.inspect_and_defend_pool(0, true),
               "inspect same quarantined pool returns false");
        expect(!engine.inspect_and_defend_pool(0, false),
               "no-anomaly inspect while isolated returns false");
        expect(engine.inspect_and_defend_pool(1, true),
               "quarantine pool 1 while isolated");
        expect(engine.is_pool_quarantined(0) && engine.is_pool_quarantined(1),
               "pools 0 and 1 are quarantined");
        expect(engine.heal_pool(0), "heal pool 0 with pool 1 still quarantined");
        expect(engine.heal_pool(1), "heal last quarantined pool triggers mitosis");
        expect(!engine.heal_pool(1), "heal already clean pool returns false");
        expect(!engine.is_pool_quarantined(1), "pool 1 healed");

        auto* bank = engine.acquire_slab(0, nullptr);
        expect(bank != nullptr, "acquire_slab with null actual_pool_out");
        if (bank) engine.release_slab(0, bank);

        engine.shutdown();
        engine.shutdown();
    }

    // 5. Zero-capacity pools: capacity=0 utilization guard + telemetry edge values
    {
        CoreEngineConfig cfg;
        cfg.initial_slab_banks_per_pool = 0;
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        cfg.requested_workers = 1;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.memory_limit = "64MB";
        cfg.duckdb.duckdb_threads = 1;
        cfg.duckdb.ring_capacity = 16;
        cfg.duckdb.flush_batch_size = 1;
        cfg.duckdb.idle_sleep_ms = 1;

        CoreRuntimeEngine engine(cfg);
        expect(engine.initialize(), "zero-bank engine initialize");
        const uint8_t routed = engine.route_optimal_pool(0);
        expect(routed < core::POOL_COUNT, "zero-bank route returns valid pool");

        engine.record_epoch_telemetry(0.0f, 0);
        engine.record_epoch_telemetry(-1.0f, 65535);
        engine.record_epoch_telemetry(350.0f, 16);
        expect(wait_until([&] { return engine.telemetry().persisted_count() >= 3; }),
               "zero-bank telemetry persisted 3 samples");
        const auto summary = engine.telemetry().query_recent_summary(10);
        expect(summary.ok, "zero-bank summary ok");
        expect(summary.sample_count >= 3, "zero-bank summary sample_count");
        expect(summary.avg_ram_utilization < 1e-9, "zero capacity utilization guard");
        expect(summary.total_isolations == 0, "zero-bank summary isolations");

        engine.shutdown();
        engine.shutdown();
    }

    // 6. SPSC ring empty/full and zero-capacity guard
    {
        storage::SpscRing<int> ring(4);
        expect(ring.empty(), "new ring empty");
        int out = -1;
        expect(!ring.pop(out), "pop empty ring fails");
        for (int i = 1; i <= 4; ++i) {
            expect(ring.push(i), "ring push within capacity");
        }
        expect(!ring.empty(), "full ring not empty");
        expect(!ring.push(5), "push into full ring fails");
        for (int i = 1; i <= 4; ++i) {
            expect(ring.pop(out) && out == i, "ring pop FIFO order");
        }
        expect(ring.empty(), "drained ring empty");
        expect(!ring.pop(out), "pop drained ring fails");

        storage::SpscRing<int> zero_ring(0);
        expect(zero_ring.empty(), "zero-capacity ring empty");
        expect(!zero_ring.push(1), "zero-capacity ring push fails");
        expect(!zero_ring.pop(out), "zero-capacity ring pop fails");
    }

    // 7. Invalid DuckDB path, summary before/after failed start, repeated stop
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = "__octulip_missing_dir_9f3c__/telemetry.duckdb";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 8;
        storage::DuckDBTelemetryBridge bridge(cfg);
        expect(!bridge.query_recent_summary(10).ok, "summary before start not ok");
        expect(!bridge.start(), "invalid db path start fails");
        expect(!bridge.query_recent_summary(10).ok, "summary after failed start not ok");
        bridge.stop();
        bridge.stop();
    }

    // 8. Invalid memory limit directly on bridge (query failure branch)
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "BOGUS_UNIT";
        cfg.ring_capacity = 8;
        storage::DuckDBTelemetryBridge bridge(cfg);
        expect(!bridge.start(), "invalid memory limit bridge start fails");
        bridge.stop();
    }

    // 9. Preloaded batches, flush thresholds, pin true branch, idle sleep branch
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;
        cfg.cold_core_id = 0;
        storage::DuckDBTelemetryBridge bridge(cfg);
        for (uint64_t i = 0; i < 5; ++i) {
            storage::TelemetrySample s{};
            s.timestamp_ns = i + 1;
            s.sentinel_isolations = 2;
            s.supervisor_active_bytes = (i == 0) ? 0 : 50;
            s.supervisor_capacity_bytes = (i == 0) ? 0 : 100;
            s.p99_latency_us = 10.0f * static_cast<float>(i + 1);
            expect(bridge.push_sample(s), "preload sample push");
        }
        expect(bridge.dropped_count() == 0, "no drops before start");
        expect(bridge.start(), "preloaded bridge start");
        expect(bridge.start(), "second bridge start returns true");
        expect(wait_until([&] { return bridge.persisted_count() == 5; }),
               "preloaded bridge persisted 5");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto summary = bridge.query_recent_summary(10);
        expect(summary.ok, "preloaded bridge summary ok");
        expect(summary.sample_count == 5, "preloaded bridge summary count");
        expect(summary.avg_p99_us > 0.0, "preloaded bridge avg p99");
        expect(summary.avg_ram_utilization > 0.0, "preloaded bridge utilization");
        expect(summary.total_isolations == 2, "preloaded bridge isolations");
        bridge.stop();
        bridge.stop();
    }

    // 10. Stop drains queued samples; cold_core_id >= 64 pin fallback
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;
        cfg.cold_core_id = 64;
        storage::DuckDBTelemetryBridge bridge(cfg);
        for (uint64_t i = 0; i < 3; ++i) {
            storage::TelemetrySample s{};
            s.timestamp_ns = 100 + i;
            expect(bridge.push_sample(s), "drain sample push");
        }
        expect(bridge.start(), "drain bridge start");
        bridge.stop();
        expect(bridge.persisted_count() == 3, "stop drains queued samples");
        expect(!bridge.query_recent_summary(10).ok, "summary after stop not ok");
    }

    // 11. Zero-capacity ring bridge: drop accounting + cold_core_id -1 pin branch
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 0;
        cfg.flush_batch_size = 1;
        cfg.idle_sleep_ms = 1;
        cfg.cold_core_id = -1;
        storage::DuckDBTelemetryBridge bridge(cfg);
        expect(bridge.start(), "zero-ring bridge start");
        storage::TelemetrySample s{};
        expect(!bridge.push_sample(s), "zero-ring push drops");
        expect(bridge.dropped_count() == 1, "zero-ring dropped count");
        expect(bridge.persisted_count() == 0, "zero-ring no persist");
        bridge.stop();
    }

    // 12. DuckDB v2.0 native array_cosine_distance vector similarity query
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 16;
        cfg.flush_batch_size = 1;
        cfg.idle_sleep_ms = 1;
        storage::DuckDBTelemetryBridge bridge(cfg);

        expect(bridge.query_similar_states({1.0f, 0.0f, 0.0f, 0.0f}, 3).empty(),
               "vector query before start empty");
        expect(bridge.start(), "vector query bridge start");

        // Guard branches + empty table
        expect(bridge.query_similar_states({1.0f, 0.0f, 0.0f, 0.0f}, 0, 10).empty(),
               "vector query top_k=0 empty");
        expect(bridge.query_similar_states({1.0f, 0.0f, 0.0f, 0.0f}, 3, 0).empty(),
               "vector query window_limit=0 empty");
        expect(bridge.query_similar_states({0.0f, 0.0f, 0.0f, 0.0f}, 3, 10).empty(),
               "vector query zero-norm empty");
        expect(bridge.query_similar_states(
                   {std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f, 0.0f}, 3, 10).empty(),
               "vector query NaN empty");
        expect(bridge.query_similar_states(
                   {std::numeric_limits<float>::infinity(), 1.0f, 0.0f, 0.0f}, 3, 10).empty(),
               "vector query Inf empty");
        expect(bridge.query_similar_states({1.0f, 0.0f, 0.0f, 0.0f}, 3, 10).empty(),
               "vector query empty table empty");

        // 4 samples: zero-norm row (filtered by NOT isnan), exact match, orthogonal, near match
        storage::TelemetrySample s0{};
        s0.timestamp_ns = 10;
        storage::TelemetrySample s1{};
        s1.timestamp_ns = 20;
        s1.p99_latency_us = 10.0f;
        s1.supervisor_active_bytes = 50;
        s1.supervisor_capacity_bytes = 100;
        s1.bandit_arm = 1;
        s1.bandit_reward = 0.0f;
        storage::TelemetrySample s2{};
        s2.timestamp_ns = 30;
        s2.p99_latency_us = 0.0f;
        s2.supervisor_active_bytes = 0;
        s2.supervisor_capacity_bytes = 100;
        s2.bandit_arm = 2;
        s2.bandit_reward = 10.0f;
        storage::TelemetrySample s3{};
        s3.timestamp_ns = 40;
        s3.p99_latency_us = 10.0f;
        s3.supervisor_active_bytes = 50;
        s3.supervisor_capacity_bytes = 100;
        s3.bandit_arm = 3;
        s3.bandit_reward = 1.0f;

        expect(bridge.push_sample(s0), "vector s0 push");
        expect(bridge.push_sample(s1), "vector s1 push");
        expect(bridge.push_sample(s2), "vector s2 push");
        expect(bridge.push_sample(s3), "vector s3 push");
        expect(wait_until([&] { return bridge.persisted_count() == 4; }),
               "vector bridge persisted 4");

        const auto matches = bridge.query_similar_states({10.0f, 0.5f, 0.0f, 0.0f}, 2, 100);
        expect(matches.size() == 2, "vector query top_k=2 size");
        if (matches.size() == 2) {
            expect(matches[0].timestamp_ns == 20, "vector match 0 ts=20");
            expect(matches[0].bandit_arm == 1, "vector match 0 arm=1");
            expect(std::fabs(matches[0].cosine_distance) < 1e-4, "vector match 0 dist~0");
            expect(matches[1].timestamp_ns == 40, "vector match 1 ts=40");
            expect(matches[1].bandit_arm == 3, "vector match 1 arm=3");
            expect(matches[1].cosine_distance > matches[0].cosine_distance,
                   "vector match 1 dist > match 0");
            expect(matches[1].cosine_distance < 0.1, "vector match 1 dist < 0.1");
        }

        const auto win_matches = bridge.query_similar_states({10.0f, 0.5f, 0.0f, 0.0f}, 2, 2);
        expect(win_matches.size() == 2, "vector window_limit=2 size");
        if (win_matches.size() == 2) {
            expect(win_matches[0].timestamp_ns == 40, "vector window match 0 ts=40");
            expect(win_matches[1].timestamp_ns == 30, "vector window match 1 ts=30");
            expect(std::fabs(win_matches[1].cosine_distance - 1.0) < 1e-3,
                   "vector window orthogonal dist~1");
        }

        bridge.stop();
    }

    // 13. DuckDB v2.0 vss HNSW index vector similarity query (with graceful fallback)
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 16;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;
        cfg.enable_vss_hnsw = true;
        storage::DuckDBTelemetryBridge bridge(cfg);
        expect(bridge.start(), "vss bridge start");

        storage::TelemetrySample s0{};
        s0.timestamp_ns = 100;
        storage::TelemetrySample s1{};
        s1.timestamp_ns = 200;
        s1.p99_latency_us = 10.0f;
        s1.supervisor_active_bytes = 50;
        s1.supervisor_capacity_bytes = 100;
        s1.bandit_arm = 1;
        s1.bandit_reward = 0.0f;
        storage::TelemetrySample s2{};
        s2.timestamp_ns = 300;
        s2.p99_latency_us = 0.0f;
        s2.supervisor_active_bytes = 0;
        s2.supervisor_capacity_bytes = 100;
        s2.bandit_arm = 2;
        s2.bandit_reward = 10.0f;

        expect(bridge.push_sample(s0), "vss s0 push");
        expect(bridge.push_sample(s1), "vss s1 push");
        expect(bridge.push_sample(s2), "vss s2 push");
        expect(wait_until([&] { return bridge.persisted_count() == 3; }),
               "vss bridge persisted 3");

        const auto matches = bridge.query_similar_states({10.0f, 0.5f, 0.0f, 0.0f}, 2, 100);
        expect(matches.size() == 2, "vss query top_k=2 size");
        if (matches.size() == 2) {
            expect(matches[0].timestamp_ns == 200, "vss match 0 ts=200");
            expect(matches[0].bandit_arm == 1, "vss match 0 arm=1");
            expect(std::fabs(matches[0].cosine_distance) < 1e-4, "vss match 0 dist~0");
            expect(matches[1].timestamp_ns == 300, "vss match 1 ts=300");
            expect(std::fabs(matches[1].cosine_distance - 1.0) < 1e-3,
                   "vss match 1 orthogonal dist~1");
        }
        std::cout << "[VSS] mode=" << (bridge.vss_hnsw_enabled() ? "HNSW" : "fallback") << '\n';
        bridge.stop();
        expect(!bridge.vss_hnsw_enabled(), "vss disabled after stop");
    }

    // 14. Regression: shutdown-after-acquire safety & active_bandit_arm / is_running
    {
        CoreEngineConfig cfg;
        cfg.requested_workers = 1;
        cfg.initial_slab_banks_per_pool = 2;
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.memory_limit = "64MB";
        cfg.duckdb.ring_capacity = 8;
        cfg.duckdb.flush_batch_size = 2;
        cfg.duckdb.idle_sleep_ms = 1;

        CoreRuntimeEngine engine(cfg);
        expect(engine.initialize(), "reg14 initialize");
        expect(engine.work_runtime().is_running(), "reg14 worker runtime is_running");
        expect(engine.active_bandit_arm() == 1, "reg14 initial active_bandit_arm");

        uint8_t actual_pool = 0xFF;
        auto* slab = engine.acquire_slab(0, &actual_pool);
        expect(slab != nullptr && actual_pool < core::POOL_COUNT, "reg14 acquire_slab before shutdown");

        // Non-finite latency input is clamped safely.
        engine.record_epoch_telemetry(std::numeric_limits<float>::quiet_NaN(), 0);
        engine.record_epoch_telemetry(-5.0f, 0);

        engine.shutdown();
        expect(!engine.is_arena_backed(), "reg14 not arena backed after shutdown");
        expect(engine.acquire_slab(0) == nullptr, "reg14 acquire_slab after shutdown returns null");
        engine.release_slab(actual_pool, slab); // must be safe no-op after shutdown
        engine.shutdown();
    }

    // 15. Regression: multi-pool quarantine reroute (2 pools quarantined, healthy neighbor succeeds)
    {
        CoreEngineConfig cfg;
        cfg.requested_workers = 1;
        cfg.initial_slab_banks_per_pool = 2;
        cfg.enable_crash_protection = false;
        cfg.enable_rt_guard = false;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.memory_limit = "64MB";
        cfg.duckdb.ring_capacity = 8;

        CoreRuntimeEngine engine(cfg);
        expect(engine.initialize(), "reg15 initialize");
        // Quarantine target pool 2 and unrelated pool 7; neighbor of 2 must still succeed.
        expect(engine.inspect_and_defend_pool(2, true), "reg15 quarantine pool 2");
        expect(engine.inspect_and_defend_pool(7, true), "reg15 quarantine pool 7");

        uint8_t routed = 0xFF;
        auto* slab = engine.acquire_slab(2, &routed);
        expect(slab != nullptr && routed != 2 && routed != 7 && !engine.is_pool_quarantined(routed),
               "reg15 reroutes around quarantined target with unrelated pool quarantined");
        if (slab) engine.release_slab(routed, slab);

        // Also quarantine one neighbor (pool 0); remaining healthy neighbor (3 or 6) must succeed.
        expect(engine.inspect_and_defend_pool(0, true), "reg15 quarantine neighbor pool 0");
        uint8_t routed2 = 0xFF;
        auto* slab2 = engine.acquire_slab(2, &routed2);
        expect(slab2 != nullptr && routed2 != 2 && routed2 != 0 && !engine.is_pool_quarantined(routed2),
               "reg15 reroutes to remaining healthy neighbor");
        if (slab2) engine.release_slab(routed2, slab2);

        engine.shutdown();
    }

    // 16. Regression: flush_batch_size=0 does not deadlock on stop
    {
        storage::DuckDBBridgeConfig cfg;
        cfg.db_path = ":memory:";
        cfg.memory_limit = "64MB";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 0;
        cfg.idle_sleep_ms = 1;

        storage::DuckDBTelemetryBridge bridge(cfg);
        expect(bridge.start(), "reg16 flush_batch_size=0 start");
        for (uint64_t i = 0; i < 3; ++i) {
            storage::TelemetrySample s{};
            s.timestamp_ns = 1000 + i;
            expect(bridge.push_sample(s), "reg16 push sample");
        }
        bridge.stop();
#if OCTULIP_HAS_DUCKDB_C_API
        expect(bridge.persisted_count() == 3, "reg16 persisted 3 samples without deadlock");
#else
        expect(bridge.persisted_count() == 0, "reg16 no fake persist without duckdb c api");
#endif
        expect(bridge.failed_flush_count() == 0, "reg16 zero failed flushes");
    }

    return failures == 0 ? 0 : 30;
}

} // namespace

int main() {
    using namespace octulip::runtime;

    CoreEngineConfig cfg{};
    cfg.initial_slab_banks_per_pool = 16; // 8 havuz * 16 slab = 2 MB kilitli slab (+384 KB petal)
    cfg.duckdb.db_path = ":memory:";
    cfg.duckdb.memory_limit = "128MB";
    cfg.duckdb.duckdb_threads = 1;

    CoreRuntimeEngine engine(cfg);
    if (!engine.initialize()) {
        std::cerr << "HATA: CoreRuntimeEngine::initialize() basarisiz!\n";
        return 1;
    }

    std::cout << "[1/4] Arena Kilitli: " << (engine.is_memory_locked() ? "EVET" : "HAYIR")
        << " | Supervizor Arena-Backed: " << (engine.is_arena_backed() ? "EVET" : "HAYIR")
        << " | Toplam Kilitli RAM: " << (engine.pinned_arena().size() / 1024) << " KB"
        << " | RT clock-ovh: " << engine.rt_start_ovh() << " tick\n";

    if (!engine.is_arena_backed()) {
        std::cerr << "HATA: Supervizor PinnedMemoryArena uzerinde baslamadi!\n";
        engine.shutdown();
        return 2;
    }

    // 2. MemoryPruningEngine + SentinelTCell testi
    std::vector<std::pair<uint8_t, octulip::core::BankPayload*>> held;
    for (int i = 0; i < 13; ++i) {
        uint8_t actual = 0;
        auto* b = engine.acquire_slab(0, &actual);
        if (b) held.push_back({actual, b});
    }
    uint8_t rerouted_pool = 0;
    auto* extra = engine.acquire_slab(0, &rerouted_pool);
    if (extra) held.push_back({rerouted_pool, extra});

    // 2b. Karantina -> Komsu Lagrange Yonlendirme -> Tam Komsu Doyumu -> heal_pool() Akisi
    const bool isolated = engine.inspect_and_defend_pool(2, true);
    if (!isolated || !engine.is_pool_quarantined(2)
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
        || engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Isolated
#endif
    ) {
        std::cerr << "HATA: Pool 2 karantinaya alinamadi!\n";
        engine.shutdown();
        return 4;
    }

    uint8_t quarantine_routed = 2;
    auto* q_slab = engine.acquire_slab(2, &quarantine_routed);
    if (!q_slab || quarantine_routed == 2 || engine.is_pool_quarantined(quarantine_routed)) {
        std::cerr << "HATA: Karantinadaki Pool 2 komsu havuza yonlendirilmedi!\n";
        engine.shutdown();
        return 5;
    }
    held.push_back({quarantine_routed, q_slab});

    // Pool 2'nin tum Lagrange komsularini ({0, 3, 6}) da karantinaya al -> nullptr donmeli
    if (!engine.inspect_and_defend_pool(0, true) ||
        !engine.inspect_and_defend_pool(3, true) ||
        !engine.inspect_and_defend_pool(6, true)) {
        std::cerr << "HATA: Komsu havuzlar karantinaya alinamadi!\n";
        engine.shutdown();
        return 6;
    }
    uint8_t blocked_routed = 0xFF;
    if (engine.acquire_slab(2, &blocked_routed) != nullptr) {
        std::cerr << "HATA: Tum komsulari karantinadaki havuz icin nullptr donmedi!\n";
        engine.shutdown();
        return 7;
    }

    // Komsulari iyilestir: Pool 2 hala karantinada oldugu icin kure henuz Isolated kalmali
    if (!engine.heal_pool(0) || !engine.heal_pool(3) || !engine.heal_pool(6) ||
        !engine.is_pool_quarantined(2)
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
        || engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Isolated
#endif
    ) {
        std::cerr << "HATA: Kismi heal_pool sonrasi karantina durumu bozuldu!\n";
        engine.shutdown();
        return 8;
    }

    // Son karantinali havuz (Pool 2) iyilestirilince mitosis() tetiklenip Orbiting'e donmeli
    if (!engine.heal_pool(2) || engine.is_pool_quarantined(2) ||
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
        engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Orbiting ||
#endif
        engine.heal_pool(2)) {
        std::cerr << "HATA: Tum karantinalar temizlenince mitosis/Orbiting donusu basarisiz!\n";
        engine.shutdown();
        return 9;
    }

    uint8_t healed_routed = 0xFF;
    auto* healed_slab = engine.acquire_slab(2, &healed_routed);
    if (!healed_slab || healed_routed != 2) {
        std::cerr << "HATA: Iyilestirilen Pool 2 dogrudan tahsis kabul etmedi!\n";
        engine.shutdown();
        return 10;
    }
    held.push_back({healed_routed, healed_slab});

    std::cout << "[2/4] Lagrange Yonlendirme: Pool 0 -> Pool " << static_cast<int>(rerouted_pool)
        << " | Karantina Yonlendirme: Pool 2 -> Pool " << static_cast<int>(quarantine_routed)
        << " | SentinelTCell Karantina+Heal: OK"
        << " (toplam=" << engine.sentinel_isolations() << ")\n";

    // 3. Work-Stealing gorevleri + gercek zamanli olcum ile LinUCB + DuckDB akisi
    std::atomic<uint64_t> counter{0};
    constexpr uint64_t kTasksPerEpoch = 1000;
    constexpr int kEpochs = 20;

    for (int epoch = 0; epoch < kEpochs; ++epoch) {
        const auto t0 = std::chrono::steady_clock::now();

        for (uint64_t i = 0; i < kTasksPerEpoch; ++i) {
            octulip::core::OctulipTask task{};
            task.fn = [](void* arg, uint32_t) {
                static_cast<std::atomic<uint64_t>*>(arg)->fetch_add(1, std::memory_order_relaxed);
            };
            task.arg = &counter;
            task.task_id = static_cast<size_t>(epoch * kTasksPerEpoch + i);
            engine.submit(task);
        }

        if (!engine.work_runtime().wait_idle(5'000'000'000ULL)) {
            std::cerr << "HATA: wait_idle zaman asimi!\n";
            engine.shutdown();
            return 3;
        }

        const auto t1 = std::chrono::steady_clock::now();
        const float elapsed_us =
        std::chrono::duration<float, std::micro>(t1 - t0).count();

        engine.record_epoch_telemetry(elapsed_us, 0);
    }

    for (auto& [p, b] : held) {
        engine.release_slab(p, b);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const auto summary = engine.telemetry().query_recent_summary(100);
    const auto profile = engine.active_tuning_profile();
    std::cout << "[3/4] Tamamlanan Gorev: " << counter.load()
        << " | Active Arm: " << engine.active_bandit_arm()
        << " (chunk=" << profile.ecs_chunk_size << ")\n";
    std::cout << "[4/4] DuckDB Persisted: " << engine.telemetry().persisted_count()
        << " | Dropped: " << engine.telemetry().dropped_count()
        << " | Rows: " << summary.sample_count
        << " | Isolations: " << summary.total_isolations
        << " | Avg Batch Latency: " << summary.avg_p99_us << " us\n";

    engine.shutdown();
    return run_extended_branch_tests();
}
