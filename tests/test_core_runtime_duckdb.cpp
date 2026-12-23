#include "runtime/core_runtime_engine.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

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
    if (!isolated || !engine.is_pool_quarantined(2) ||
        engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Isolated) {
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
        !engine.is_pool_quarantined(2) ||
        engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Isolated) {
        std::cerr << "HATA: Kismi heal_pool sonrasi karantina durumu bozuldu!\n";
        engine.shutdown();
        return 8;
    }

    // Son karantinali havuz (Pool 2) iyilestirilince mitosis() tetiklenip Orbiting'e donmeli
    if (!engine.heal_pool(2) || engine.is_pool_quarantined(2) ||
        engine.sentinel().get_sphere_state() != octulip::colony::SphereState::Orbiting ||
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
        << " | Active Arm: " << engine.bandit().last_arm()
        << " (chunk=" << profile.ecs_chunk_size << ")\n";
    std::cout << "[4/4] DuckDB Persisted: " << engine.telemetry().persisted_count()
        << " | Dropped: " << engine.telemetry().dropped_count()
        << " | Rows: " << summary.sample_count
        << " | Isolations: " << summary.total_isolations
        << " | Avg Batch Latency: " << summary.avg_p99_us << " us\n";

    engine.shutdown();
    return 0;
}
