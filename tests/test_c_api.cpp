// ============================================================================
// tests/test_c_api.cpp — C-ABI / DLL doğrulaması (v1.8.0)
//
// v1.8.0 düzeltmeleri:
//  1) GTest'e taşındı: main() KALDIRILDI (CMake GTest::gtest_main linkliyor;
//     dosyada ayrı main olsa ODR/linker çakışması olurdu).
//  2) Sprint 12 senaryosu (push/pop/SQL) TEST'lere çevrildi; assert'ler
//     Release'de no-op olduğu için GTest makroları kullanıldı.
//  3) Yanlışlıkla main() İÇİNE yapıştırılmış ECS bloğu dosya kapsamına
//     taşındı (namespace + TEST fonksiyon gövdesi içinde tanımlanamaz).
//  4) ECS beklenti düzeltmesi: bileşen değeri 7.0'a yalnızca 2. geçişte
//     ulaşır (5 -> 6 -> 7), dolayısıyla ok sayacı kN olur (2*kN değil).
//  5) __popcnt -> std::popcount (<bit>, taşınabilir).
// ============================================================================

#include <gtest/gtest.h>
#include "c_api/octulip_c_api.h"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
#include "c_api/octulip_ai.h"
#endif
#include "ecs/registry.hpp"
#include "runtime/core_runtime_engine.hpp"

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// License guard: must run before any successful verification in this process.
// ---------------------------------------------------------------------------
#if __has_include("security/license_manager.hpp")
TEST(CApi, UnvalidatedLicenseGuards) {
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_NONE);

    EXPECT_EQ(octulip_create(), nullptr);
    EXPECT_EQ(octulip_engine_create(), nullptr);

    OctulipRuntimeConfig rt_cfg{};
    rt_cfg.num_workers = 1;
    EXPECT_EQ(octulip_runtime_create_ex(&rt_cfg), nullptr);
    EXPECT_EQ(octulip_runtime_create(1, false), nullptr);

    OctulipCoreEngineConfig ce_cfg{};
    ce_cfg.requested_workers = 1;
    EXPECT_EQ(octulip_core_engine_create(&ce_cfg), nullptr);
}
#else
TEST(CApi, OpenCoreAllowsUnlicensedCreate) {
    EXPECT_NE(octulip_get_license_tier(), OCTULIP_TIER_NONE);
    OctulipHandle h = octulip_create();
    ASSERT_NE(h, nullptr);
    octulip_destroy(h);
}
#endif

// ---------------------------------------------------------------------------
// Sprint 12: C-ABI paket yolu (push -> pop, sıra korunumu)
// ---------------------------------------------------------------------------
TEST(CApi, PacketPushPopInOrder) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    OctulipPacket p1{};
    p1.id = 1;
    p1.x = 10.0f; p1.y = 20.0f; p1.z = 30.0f;

    EXPECT_TRUE(octulip_push_packet(engine, &p1));

    OctulipPacket out{};
    ASSERT_TRUE(octulip_pop_packet(engine, &out));
    EXPECT_EQ(out.id, 1u);
    EXPECT_FLOAT_EQ(out.x, 10.0f);
    EXPECT_FLOAT_EQ(out.y, 20.0f);
    EXPECT_FLOAT_EQ(out.z, 30.0f);

    octulip_destroy(engine);
}

TEST(CApi, PacketPushPopFull48BytesRoundTrip) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    OctulipPacket p{};
    p.x = 1.0f; p.y = 2.0f; p.z = 3.0f; p.w = 4.0f;
    p.vx = 5.0f; p.vy = 6.0f; p.vz = 7.0f; p.vw = 8.0f;
    p.payload[0] = 9.0f; p.payload[1] = 10.0f; p.payload[2] = 11.0f; p.payload[3] = 12.0f;
    p.id = 1;
    p.channel = 0x12345678u;
    p.flags = 0xA5u;
    for (uint8_t i = 0; i < 7; ++i) {
        p.reserved[i] = static_cast<uint8_t>(0x10u + i);
    }
    ASSERT_TRUE(octulip_push_packet(engine, &p));

    OctulipPacket out{};
    std::memset(&out, 0xCC, sizeof(out));
    ASSERT_TRUE(octulip_pop_packet(engine, &out));
    EXPECT_EQ(std::memcmp(&out, &p, sizeof(OctulipPacket)), 0);

    octulip_destroy(engine);
}

// ---------------------------------------------------------------------------
// Sprint 12: Hibrit SQL routing (DuckDB seçimi)
// ---------------------------------------------------------------------------
TEST(CApi, HybridSqlRouting) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    int32_t routed_to_duckdb = 0;
    const int32_t rows =
        octulip_execute_sql(engine, "SELECT COUNT(*) FROM state", &routed_to_duckdb);
    EXPECT_GT(rows, 0);
    EXPECT_EQ(routed_to_duckdb, 1);

    octulip_destroy(engine);
}

// ---------------------------------------------------------------------------
// Null-guard sözleşmesi: handle'sız çağrılar asla crash etmemeli
// ---------------------------------------------------------------------------
TEST(CApi, NullGuards) {
    EXPECT_FALSE(octulip_push_packet(nullptr, nullptr));
    EXPECT_FALSE(octulip_pop_packet(nullptr, nullptr));
    EXPECT_EQ(octulip_get_processed_count(nullptr), 0ull);
    EXPECT_EQ(octulip_execute_sql(nullptr, "SELECT 1", nullptr), -1);
    EXPECT_FALSE(octulip_core_engine_inspect_pool(nullptr, 0, true));
    EXPECT_FALSE(octulip_core_engine_heal_pool(nullptr, 0));
    EXPECT_FALSE(octulip_core_engine_is_pool_quarantined(nullptr, 0));
}

#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
// ---------------------------------------------------------------------------
// AI bandit null-guard assertions: valid handle + nullptr context → -1
// ---------------------------------------------------------------------------
TEST(CApi, AiBanditNullGuards) {
    OctulipBanditHandle bandit = octulip_ai_bandit_create(4, 3, 1.0, 0);
    ASSERT_NE(bandit, nullptr);

    // valid handle + nullptr context should return -1
    EXPECT_EQ(octulip_ai_bandit_choose(bandit, nullptr), -1);

    // valid handle + nullptr context should return -1
    EXPECT_EQ(octulip_ai_bandit_update(bandit, 0, nullptr, 0.0), -1);

    octulip_ai_bandit_destroy(bandit);
}
#endif

// ---------------------------------------------------------------------------
// Runtime fingerprint JSON tiny buffer cap assertion: returns -2
// ---------------------------------------------------------------------------
TEST(CApi, RtFingerprintJsonTinyBuffer) {
    // tiny buffer (1 byte) should return -2 (buffer yetersiz)
    char cap[1]{};
    EXPECT_EQ(octulip_rt_fingerprint_json(cap, 1), -2);
}

// ============================================================================
// v1.8.0: ECS gerçek dispatch doğrulaması (dense arena + chunk'li dağıtım)
// ============================================================================
namespace {
std::atomic<uint64_t> g_ecs_count{0};
std::atomic<uint64_t> g_ecs_ok{0};
std::atomic<uint32_t> g_ecs_worker_mask{0};

void ecs_test_system(void* data, uint32_t count, uint32_t worker_id) {
    auto* p = static_cast<float*>(data);
    for (uint32_t i = 0; i < count; ++i) {
        p[i * 3 + 0] += 1.0f;
        // Değer 7.0'a yalnızca 2. geçişte ulaşır (5 -> 6 -> 7)
        if (p[i * 3 + 0] == 7.0f && p[i * 3 + 1] == 0.0f && p[i * 3 + 2] == 0.0f) {
            g_ecs_ok.fetch_add(1, std::memory_order_relaxed);
        }
    }
    g_ecs_count.fetch_add(count, std::memory_order_relaxed);
    g_ecs_worker_mask.fetch_or(1u << worker_id, std::memory_order_relaxed);
}
} // namespace

TEST(OctulipEcsDispatch, RealDataChunkedDispatch) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    g_ecs_count.store(0);
    g_ecs_ok.store(0);
    g_ecs_worker_mask.store(0);

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);

    constexpr uint32_t kN   = 1000;
    constexpr uint32_t kCSZ = 12; // 3 x float

    std::vector<uint64_t> ids(kN);
    for (uint32_t i = 0; i < kN; ++i) {
        ids[i] = octulip_ecs_create_entity(ecs, 0);
        EXPECT_NE(ids[i], 0u) << "entity " << i << ": id 0 dondu";
        const float pos[3] = { 5.0f, 0.0f, 0.0f };
        ASSERT_TRUE(octulip_ecs_set_component(ecs, ids[i], pos, kCSZ))
            << "entity " << i << " icin set_component basarisiz";
    }

    // Boyut tutarsızliği reddi: arenada 12B stride var, 8B reddedilmeli
    const float bad[2] = {1.f, 2.f};
    EXPECT_FALSE(octulip_ecs_set_component(ecs, ids[0], bad, 8));

    OctulipRuntimeHandle rt = octulip_runtime_create(8, true);
    ASSERT_NE(rt, nullptr);
    octulip_runtime_start(rt);

    // 1. gecis: 5 -> 6 (ok sayilmaz) | 2. gecis: 6 -> 7 (ok = kN)
    octulip_ecs_dispatch_system(rt, ecs, 0, kCSZ, &ecs_test_system);
    octulip_ecs_dispatch_system(rt, ecs, 0, 0,     &ecs_test_system); // 0 -> arena stride

    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);

    // Toplam islenen bilesen: 2 gecis x kN
    EXPECT_EQ(g_ecs_count.load(), 2ull * kN);
    // Deger dogru bicimde 7.0'a ulasan bilesen: yalnizca 2. gecis (kN adet)
    EXPECT_EQ(g_ecs_ok.load(), static_cast<uint64_t>(kN));
    // En az 2 farkli worker dokundu (8 worker'da genelde hepsi)
    EXPECT_GE(std::popcount(g_ecs_worker_mask.load()), 2u);

    octulip_ecs_destroy_registry(ecs);
    octulip_engine_destroy(eng);
}

TEST(CApi, EcsDispatchOnUnstartedRuntimeReturnsImmediately) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);

    const uint64_t id = octulip_ecs_create_entity(ecs, 0);
    ASSERT_NE(id, 0u);
    const float pos[3] = {1.0f, 2.0f, 3.0f};
    ASSERT_TRUE(octulip_ecs_set_component(ecs, id, pos, sizeof(pos)));

    OctulipRuntimeHandle rt = octulip_runtime_create(2, false);
    ASSERT_NE(rt, nullptr);

    g_ecs_count.store(0);
    octulip_ecs_dispatch_system(rt, ecs, 0, sizeof(pos), &ecs_test_system);
    EXPECT_EQ(g_ecs_count.load(), 0u);

    octulip_runtime_destroy(rt);
    octulip_ecs_destroy_registry(ecs);
    octulip_engine_destroy(eng);
}

TEST(CApi, CoreEnginePoolQuarantineAndHeal) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipCoreEngineConfig cfg{};
    cfg.requested_workers           = 2;
    cfg.initial_slab_banks_per_pool = 4;
    cfg.enable_crash_protection     = 0;
    cfg.enable_rt_guard             = 0;
    cfg.boost_worker_priority       = 0;
    cfg.idle_policy                 = 1;
    cfg.duckdb_path                 = ":memory:";
    cfg.duckdb_threads              = 1;

    OctulipCoreEngineHandle engine = octulip_core_engine_create(&cfg);
    ASSERT_NE(engine, nullptr);

    EXPECT_FALSE(octulip_core_engine_is_pool_quarantined(engine, 3));
    EXPECT_TRUE(octulip_core_engine_inspect_pool(engine, 3, true));
    EXPECT_TRUE(octulip_core_engine_is_pool_quarantined(engine, 3));
    EXPECT_TRUE(octulip_core_engine_heal_pool(engine, 3));
    EXPECT_FALSE(octulip_core_engine_is_pool_quarantined(engine, 3));
    EXPECT_FALSE(octulip_core_engine_heal_pool(engine, 3));

    octulip_core_engine_destroy(engine);
}

// ============================================================================
// C-API edge-case coverage: null guards, invalid arguments, count == 0,
// out-of-range pool ids, invalid license paths, lifecycle boundaries.
// ============================================================================
namespace {
std::atomic<uint32_t> g_dispatch_guard_calls{0};
std::atomic<uint32_t> g_runtime_task_count{0};

void dispatch_guard_system(void*, uint32_t, uint32_t) {
    g_dispatch_guard_calls.fetch_add(1, std::memory_order_relaxed);
}

void runtime_test_task(void*, uint32_t) {
    g_runtime_task_count.fetch_add(1, std::memory_order_relaxed);
}

std::atomic<uint32_t> g_idle_gate_entered{0};
std::atomic<bool> g_idle_gate_open{false};

void idle_blocker_task(void*, uint32_t) {
    g_idle_gate_entered.fetch_add(1, std::memory_order_release);
    while (!g_idle_gate_open.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}
} // namespace

#if __has_include("security/license_manager.hpp")
TEST(CApi, LicenseInvalidPathsAndTier) {
    EXPECT_FALSE(octulip_verify_license(nullptr));
    EXPECT_FALSE(octulip_verify_license(""));
    EXPECT_FALSE(octulip_verify_license("SHORT"));
    EXPECT_FALSE(octulip_verify_license("XXXX-IND-1234567890123456"));
    EXPECT_FALSE(octulip_verify_license("OCTU-FOO-1234567890123456"));
    EXPECT_FALSE(octulip_verify_license("OCTU-IND-1234567890123"));
    EXPECT_FALSE(octulip_verify_license("OCTU-IND-1234567890123!"));

    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_TEAM);

    // Invalid attempts after a successful verification must not change tier.
    EXPECT_FALSE(octulip_verify_license(nullptr));
    EXPECT_FALSE(octulip_verify_license("OCTU-IND-1234567890123!"));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_TEAM);
}
#endif

TEST(CApi, HandlePacketAndSqlEdgeCases) {
    octulip_destroy(nullptr);

    OctulipPacket pkt{};
    pkt.id = 1;
    OctulipPacket out{};

    EXPECT_FALSE(octulip_push_packet(nullptr, &pkt));
    EXPECT_FALSE(octulip_push_packet(nullptr, nullptr));
    EXPECT_FALSE(octulip_pop_packet(nullptr, &out));
    EXPECT_FALSE(octulip_pop_packet(nullptr, nullptr));
    EXPECT_EQ(octulip_get_processed_count(nullptr), 0u);
    EXPECT_EQ(octulip_execute_sql(nullptr, "SELECT 1", nullptr), -1);
    EXPECT_EQ(octulip_execute_sql(nullptr, nullptr, nullptr), -1);

    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    OctulipHandle handle = octulip_create();
    ASSERT_NE(handle, nullptr);

    EXPECT_FALSE(octulip_push_packet(handle, nullptr));
    EXPECT_FALSE(octulip_pop_packet(handle, nullptr));
    EXPECT_FALSE(octulip_pop_packet(handle, &out)); // empty ring
    EXPECT_EQ(octulip_execute_sql(handle, nullptr, nullptr), -1);

    // Stale (id < expected) and out-of-window packets are rejected.
    OctulipPacket stale{};
    stale.id = 0;
    EXPECT_FALSE(octulip_push_packet(handle, &stale));
    OctulipPacket out_of_window{};
    out_of_window.id = 1000;
    EXPECT_FALSE(octulip_push_packet(handle, &out_of_window));
    EXPECT_EQ(octulip_get_processed_count(handle), 0u);

    // Non-analytical SQL routes to SQLite WAL; null out pointer is allowed.
    int32_t routed = -1;
    EXPECT_EQ(octulip_execute_sql(handle, "INSERT INTO state VALUES (1)", &routed), 1);
    EXPECT_EQ(routed, 0);
    EXPECT_EQ(octulip_execute_sql(handle, "SELECT * FROM state", nullptr), 1);

    octulip_destroy(handle);
}

TEST(CApi, RuntimeConfigAndLifecycleGuards) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    octulip_runtime_destroy(nullptr);
    octulip_runtime_start(nullptr);
    octulip_runtime_stop(nullptr);
    EXPECT_EQ(octulip_runtime_wait_idle(nullptr, 0), -1);
    octulip_runtime_submit(nullptr, runtime_test_task, nullptr, 0);

    EXPECT_EQ(octulip_runtime_create_ex(nullptr), nullptr);
    EXPECT_EQ(octulip_runtime_create(0, false), nullptr);
    EXPECT_EQ(octulip_runtime_create(65, false), nullptr);

    OctulipRuntimeConfig bad{};
    EXPECT_EQ(octulip_runtime_create_ex(&bad), nullptr); // num_workers == 0
    bad.num_workers = 65;
    EXPECT_EQ(octulip_runtime_create_ex(&bad), nullptr);

    // CUSTOM with null core_map and Hot idle policy falls back to empty map.
    bad.num_workers = 1;
    bad.cpu_policy = OCTULIP_CPU_CUSTOM;
    bad.core_map = nullptr;
    bad.idle_policy = 0;
    bad.inbox_capacity = 0;
    OctulipRuntimeHandle hot = octulip_runtime_create_ex(&bad);
    ASSERT_NE(hot, nullptr);
    uint32_t empty_map[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    EXPECT_EQ(octulip_runtime_get_core_map(hot, empty_map, 2), 0u);
    octulip_runtime_destroy(hot);

    OctulipRuntimeConfig custom{};
    custom.num_workers = 3;
    custom.cpu_policy = OCTULIP_CPU_CUSTOM;
    const uint32_t cores[3] = {3, 1, 2};
    custom.core_map = cores;
    custom.pin_cores = 0;
    custom.boost_priority = 0;
    custom.idle_policy = 1;
    custom.inbox_capacity = 64;
    OctulipRuntimeHandle rt = octulip_runtime_create_ex(&custom);
    ASSERT_NE(rt, nullptr);

    uint32_t map_out[8]{};
    EXPECT_EQ(octulip_runtime_get_core_map(rt, map_out, 8), 3u);
    EXPECT_EQ(map_out[0], 3u);
    EXPECT_EQ(map_out[1], 1u);
    EXPECT_EQ(map_out[2], 2u);
    EXPECT_EQ(octulip_runtime_get_core_map(rt, nullptr, 8), 0u);
    EXPECT_EQ(octulip_runtime_get_core_map(nullptr, map_out, 8), 0u);
    EXPECT_EQ(octulip_runtime_get_core_map(rt, map_out, 0), 0u);

    uint32_t partial[2]{};
    EXPECT_EQ(octulip_runtime_get_core_map(rt, partial, 2), 2u);
    EXPECT_EQ(partial[0], 3u);
    EXPECT_EQ(partial[1], 1u);

    OctulipRuntimeStats stats{};
    octulip_runtime_get_stats(nullptr, &stats);
    octulip_runtime_get_stats(rt, nullptr);
    octulip_runtime_get_stats(rt, &stats);
    EXPECT_EQ(stats.active_workers, 3u);
    EXPECT_EQ(stats.total_tasks_executed, 0u);

    // Queues are empty before start; stop-before-start is a safe no-op.
    EXPECT_EQ(octulip_runtime_wait_idle(rt, 0), 1);
    octulip_runtime_stop(rt);
    octulip_runtime_start(rt);
    octulip_runtime_submit(rt, nullptr, nullptr, 0); // null func ignored

    g_runtime_task_count.store(0);
    octulip_runtime_submit(rt, runtime_test_task, nullptr, 0);
    EXPECT_EQ(octulip_runtime_wait_idle(rt, 2000000000ull), 1);
    for (int i = 0; i < 100000 && g_runtime_task_count.load() == 0; ++i) {
        std::this_thread::yield();
    }
    EXPECT_EQ(g_runtime_task_count.load(), 1u);

    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);
}

TEST(CApi, EngineFeedGuardsAndLifecycle) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    EXPECT_FALSE(octulip_engine_init(nullptr));
    octulip_engine_destroy(nullptr);
    EXPECT_EQ(octulip_engine_acquire_feed(nullptr, 0), nullptr);
    octulip_engine_commit_feed(nullptr, 0, 0);

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    EXPECT_TRUE(octulip_engine_init(eng));
    void* feed = octulip_engine_acquire_feed(eng, 0);
    ASSERT_NE(feed, nullptr);
    octulip_engine_commit_feed(eng, 0, 8);
    octulip_engine_commit_feed(eng, 255, 8); // out-of-range pool is a no-op
    octulip_engine_destroy(eng);
}

TEST(CApi, EcsGuardsAndInvalidArguments) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    EXPECT_EQ(octulip_ecs_create_registry(nullptr), nullptr);
    octulip_ecs_destroy_registry(nullptr);
    EXPECT_EQ(octulip_ecs_create_entity(nullptr, 0), 0u);
    const float pos[3] = {1.0f, 2.0f, 3.0f};
    EXPECT_FALSE(octulip_ecs_set_component(nullptr, 0, pos, sizeof(pos)));

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);

    EXPECT_FALSE(octulip_ecs_set_component(ecs, 0, pos, sizeof(pos))); // null entity
    const uint64_t huge_idx_entity = (1ull << 32) | 5000ull; // generation 1, pool 0, index 5000
    EXPECT_FALSE(octulip_ecs_set_component(ecs, huge_idx_entity, pos, sizeof(pos)));

    const uint64_t id = octulip_ecs_create_entity(ecs, 0);
    ASSERT_NE(id, 0u);
    EXPECT_FALSE(octulip_ecs_set_component(ecs, id, nullptr, sizeof(pos)));
    EXPECT_FALSE(octulip_ecs_set_component(ecs, id, pos, 0));
    EXPECT_TRUE(octulip_ecs_set_component(ecs, id, pos, sizeof(pos)));

    OctulipRuntimeHandle rt = octulip_runtime_create(2, false);
    ASSERT_NE(rt, nullptr);

    g_dispatch_guard_calls.store(0);
    octulip_ecs_dispatch_system(nullptr, ecs, 0, sizeof(pos), dispatch_guard_system);
    octulip_ecs_dispatch_system(rt, nullptr, 0, sizeof(pos), dispatch_guard_system);
    octulip_ecs_dispatch_system(rt, ecs, 0, sizeof(pos), nullptr);
    octulip_ecs_dispatch_system(rt, ecs, 255, sizeof(pos), dispatch_guard_system); // invalid pool
    octulip_ecs_dispatch_system(rt, ecs, 1, 0, dispatch_guard_system); // empty pool arena
    octulip_ecs_dispatch_system(rt, ecs, 0, 8, dispatch_guard_system); // size mismatch
    EXPECT_EQ(g_dispatch_guard_calls.load(), 0u);

    octulip_runtime_destroy(rt);
    octulip_ecs_destroy_registry(ecs);
    octulip_engine_destroy(eng);
}

TEST(CApi, CoreStatsGuardsAndPartialFill) {
    OctulipCoreStats stats{};
    stats.total_processed_packets = 123;
    octulip_get_core_stats(nullptr, nullptr, nullptr); // no crash
    octulip_get_core_stats(nullptr, nullptr, &stats);
    EXPECT_EQ(stats.total_processed_packets, 0u);
    EXPECT_EQ(stats.total_tasks_executed, 0u);
    EXPECT_EQ(stats.total_tasks_stolen, 0u);
    EXPECT_EQ(stats.active_workers, 0u);
    EXPECT_EQ(stats.tma_bank_capacity, 0u);
    EXPECT_EQ(stats.sentinel_isolations, 0u);

    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    OctulipHandle handle = octulip_create();
    ASSERT_NE(handle, nullptr);

    for (uint32_t id = 1; id <= 2; ++id) {
        OctulipPacket p{};
        p.id = id;
        ASSERT_TRUE(octulip_push_packet(handle, &p));
    }
    OctulipPacket out{};
    ASSERT_TRUE(octulip_pop_packet(handle, &out));
    ASSERT_TRUE(octulip_pop_packet(handle, &out));

    octulip_get_core_stats(handle, nullptr, &stats);
    EXPECT_EQ(stats.total_processed_packets, 2u);
    EXPECT_EQ(stats.total_tasks_executed, 0u);
    EXPECT_EQ(stats.active_workers, 0u);

    OctulipRuntimeHandle rt = octulip_runtime_create(2, false);
    ASSERT_NE(rt, nullptr);
    octulip_get_core_stats(nullptr, rt, &stats);
    EXPECT_EQ(stats.total_processed_packets, 0u);
    EXPECT_EQ(stats.total_tasks_executed, 0u);
    EXPECT_EQ(stats.active_workers, 2u);
    EXPECT_EQ(stats.tma_bank_capacity, 0u);
    EXPECT_EQ(stats.sentinel_isolations, 0u);

    octulip_get_core_stats(handle, rt, &stats);
    EXPECT_EQ(stats.total_processed_packets, 2u);
    EXPECT_EQ(stats.active_workers, 2u);

    octulip_runtime_destroy(rt);
    octulip_destroy(handle);
}

TEST(CApi, MathBatchTransformGuards) {
    OctulipMat4 identity{};
    for (int i = 0; i < 4; ++i) {
        identity.m[i * 4 + i] = 1.0f;
    }

    octulip_math_batch_transform_aos(identity, nullptr, 4); // null data no-op
    float data[3] = {1.0f, 2.0f, 3.0f};
    octulip_math_batch_transform_aos(identity, data, 0);    // count == 0 no-op
    EXPECT_FLOAT_EQ(data[0], 1.0f);
    EXPECT_FLOAT_EQ(data[1], 2.0f);
    EXPECT_FLOAT_EQ(data[2], 3.0f);

    octulip_math_batch_transform_aos(identity, data, 1);    // identity transform
    EXPECT_FLOAT_EQ(data[0], 1.0f);
    EXPECT_FLOAT_EQ(data[1], 2.0f);
    EXPECT_FLOAT_EQ(data[2], 3.0f);
}

TEST(CApi, BloomAndGpuNullGuardsAndLifecycle) {
    EXPECT_FALSE(octulip_bloom_check(nullptr, 42));
    octulip_bloom_add(nullptr, 42);
    octulip_bloom_clear(nullptr);
    octulip_bloom_destroy(nullptr);

    OctulipBloomHandle bloom = octulip_bloom_create(123);
    ASSERT_NE(bloom, nullptr);
    EXPECT_FALSE(octulip_bloom_check(bloom, 42));
    octulip_bloom_add(bloom, 42);
    EXPECT_TRUE(octulip_bloom_check(bloom, 42));
    octulip_bloom_clear(bloom);
    EXPECT_FALSE(octulip_bloom_check(bloom, 42));
    octulip_bloom_destroy(bloom);

    octulip_gpu_destroy(nullptr);
    octulip_gpu_dispatch(nullptr);
    octulip_gpu_prepare(nullptr, nullptr, nullptr, nullptr, 1);
    EXPECT_EQ(octulip_gpu_get_block_count(nullptr), 0u);

#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
    OctulipGpuHandle gpu = octulip_gpu_create();
    ASSERT_NE(gpu, nullptr);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 0u);

    float x[9]{};
    float y[9]{};
    float z[9]{};
    octulip_gpu_prepare(gpu, nullptr, y, z, 9);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 0u);
    octulip_gpu_prepare(gpu, x, nullptr, z, 9);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 0u);
    octulip_gpu_prepare(gpu, x, y, nullptr, 9);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 0u);
    octulip_gpu_prepare(gpu, x, y, z, 0); // count == 0 no-op
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 0u);

    octulip_gpu_prepare(gpu, x, y, z, 9);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 2u); // ceil(9 / 8)
    octulip_gpu_dispatch(gpu);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 2u);
    octulip_gpu_destroy(gpu);
#else
    EXPECT_EQ(octulip_gpu_create(), nullptr);
#endif
}

TEST(CApi, CoreEngineNullGuardsAndSummary) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    octulip_core_engine_destroy(nullptr);
    octulip_core_engine_submit(nullptr, runtime_test_task, nullptr, 0);
    EXPECT_EQ(octulip_core_engine_wait_idle(nullptr, 0), -1);
    octulip_core_engine_record_epoch(nullptr, 1.0f, 0);
    OctulipTelemetrySummary summary{};
    EXPECT_FALSE(octulip_core_engine_get_summary(nullptr, 10, &summary));
    EXPECT_FALSE(octulip_core_engine_get_summary(nullptr, 10, nullptr));

    // Null cfg uses default engine configuration.
    OctulipCoreEngineHandle default_engine = octulip_core_engine_create(nullptr);
    ASSERT_NE(default_engine, nullptr);
    octulip_core_engine_destroy(default_engine);

    OctulipCoreEngineConfig cfg{};
    cfg.requested_workers = 2;
    cfg.initial_slab_banks_per_pool = 2;
    cfg.enable_crash_protection = 0;
    cfg.enable_rt_guard = 0;
    cfg.boost_worker_priority = 0;
    cfg.idle_policy = 1;
    cfg.duckdb_path = ":memory:";
    cfg.duckdb_threads = 1;

    OctulipCoreEngineHandle engine = octulip_core_engine_create(&cfg);
    ASSERT_NE(engine, nullptr);

    EXPECT_FALSE(octulip_core_engine_get_summary(engine, 10, nullptr));
    EXPECT_EQ(octulip_core_engine_wait_idle(engine, 1000000000ull), 1);
    octulip_core_engine_submit(engine, nullptr, nullptr, 0); // null func ignored

    EXPECT_FALSE(octulip_core_engine_inspect_pool(engine, 255, true));
    EXPECT_FALSE(octulip_core_engine_heal_pool(engine, 255));
    EXPECT_FALSE(octulip_core_engine_is_pool_quarantined(engine, 255));
    EXPECT_FALSE(octulip_core_engine_inspect_pool(engine, 0, false));
    EXPECT_FALSE(octulip_core_engine_is_pool_quarantined(engine, 0));

    octulip_core_engine_record_epoch(engine, 12.5f, 0);
    OctulipTelemetrySummary out{};
    octulip_core_engine_get_summary(engine, 10, &out);
    EXPECT_GE(out.avg_p99_us, 0.0);
    EXPECT_LE(out.avg_p99_us, 1000.0);
    EXPECT_GE(out.avg_ram_utilization, 0.0);
    EXPECT_LE(out.avg_ram_utilization, 1.0);
    EXPECT_TRUE(out.active_chunk_size == 128u || out.active_chunk_size == 256u ||
                out.active_chunk_size == 512u || out.active_chunk_size == 1024u);
    EXPECT_TRUE(out.memory_locked == 0 || out.memory_locked == 1);
    EXPECT_TRUE(out.arena_backed == 0 || out.arena_backed == 1);

    octulip_core_engine_destroy(engine);
}

TEST(CApi, EncryptDecryptNullTamperedValid) {
    EXPECT_FALSE(octulip_encrypt_packet(nullptr, 0, 0));
    EXPECT_FALSE(octulip_decrypt_packet(nullptr, 0, 0));

    alignas(64) OctulipPacket pkt{};
    pkt.id = 7;
    pkt.x = 1.5f;
    pkt.y = -2.25f;
    pkt.z = 3.75f;
    pkt.w = -4.5f;
    pkt.vx = 5.25f;
    pkt.vy = -6.75f;
    pkt.vz = 7.125f;
    pkt.vw = -8.25f;
    for (int i = 0; i < 4; ++i) {
        pkt.payload[i] = static_cast<float>(i) + 0.5f;
    }
    const OctulipPacket original = pkt;

    constexpr uint64_t kKeyLow  = 0x0123456789ABCDEFull;
    constexpr uint64_t kKeyHigh = 0xFEDCBA9876543210ull;

    ASSERT_TRUE(octulip_encrypt_packet(&pkt, kKeyLow, kKeyHigh));

    // Wrong key must fail authentication and leave payload untouched.
    EXPECT_FALSE(octulip_decrypt_packet(&pkt, kKeyLow ^ 1ull, kKeyHigh));

    // Correct key restores all 48 payload bytes.
    ASSERT_TRUE(octulip_decrypt_packet(&pkt, kKeyLow, kKeyHigh));
    EXPECT_EQ(std::memcmp(&pkt, &original, 48), 0);

    // Tampered authentication tag (OctulipPacket::flags overlaps auth_tag[0]).
    ASSERT_TRUE(octulip_encrypt_packet(&pkt, kKeyLow, kKeyHigh));
    pkt.flags ^= 0x01u;
    EXPECT_FALSE(octulip_decrypt_packet(&pkt, kKeyLow, kKeyHigh));
}

TEST(CApi, RuntimeCpuAndIdlePolicyVariants) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    // AUTO + Eco idle + boost priority.
    OctulipRuntimeConfig eco{};
    eco.num_workers = 1;
    eco.cpu_policy = OCTULIP_CPU_AUTO;
    eco.idle_policy = 2;
    eco.boost_priority = 1;
    eco.inbox_capacity = 0;
    OctulipRuntimeHandle eco_rt = octulip_runtime_create_ex(&eco);
    ASSERT_NE(eco_rt, nullptr);
    uint32_t auto_map[4]{};
    EXPECT_EQ(octulip_runtime_get_core_map(eco_rt, auto_map, 4), 1u);
    octulip_runtime_destroy(eco_rt);

    // AUTO request larger than detected topology -> sequential fallback (empty map).
    OctulipRuntimeConfig big{};
    big.num_workers = 64;
    big.cpu_policy = OCTULIP_CPU_AUTO;
    big.idle_policy = 9; // invalid -> Adaptive
    big.pin_cores = 0;
    big.boost_priority = 0;
    big.inbox_capacity = 64;
    OctulipRuntimeHandle big_rt = octulip_runtime_create_ex(&big);
    ASSERT_NE(big_rt, nullptr);
    uint32_t big_map[128]{};
    EXPECT_EQ(octulip_runtime_get_core_map(big_rt, big_map, 128), 0u);
    octulip_runtime_destroy(big_rt);

    // Valid cpu_policy sequential fallback.
    OctulipRuntimeConfig seq{};
    seq.num_workers = 1;
    seq.cpu_policy = OCTULIP_CPU_SEQUENTIAL;
    seq.idle_policy = 1;
    OctulipRuntimeHandle seq_rt = octulip_runtime_create_ex(&seq);
    ASSERT_NE(seq_rt, nullptr);
    octulip_runtime_destroy(seq_rt);
}

namespace {
std::atomic<uint64_t> g_multi_chunk_components{0};
std::atomic<uint32_t> g_multi_chunk_calls{0};
std::atomic<uint32_t> g_multi_chunk_max{0};

void multi_chunk_system(void* data, uint32_t count, uint32_t) {
    auto* p = static_cast<uint8_t*>(data);
    if (count > 0) {
        p[0] = static_cast<uint8_t>(p[0] + 1);
    }
    g_multi_chunk_components.fetch_add(count, std::memory_order_relaxed);
    g_multi_chunk_calls.fetch_add(1, std::memory_order_relaxed);
    uint32_t prev = g_multi_chunk_max.load(std::memory_order_relaxed);
    while (count > prev && !g_multi_chunk_max.compare_exchange_weak(
                               prev, count, std::memory_order_relaxed)) {
    }
}
} // namespace

TEST(CApi, EcsMultiBankChunkingAndZeroCountArena) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    g_multi_chunk_components.store(0);
    g_multi_chunk_calls.store(0);
    g_multi_chunk_max.store(0);

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);

    // 160B stride -> 102 components/bank; 300 components spans 3 banks
    // (102 + 102 + 96) and produces multiple chunks (>256 total components).
    constexpr uint32_t kN   = 300;
    constexpr uint32_t kCSZ = 160;
    std::vector<uint8_t> comp(kCSZ, 0);
    std::vector<uint64_t> ids(kN);
    for (uint32_t i = 0; i < kN; ++i) {
        ids[i] = octulip_ecs_create_entity(ecs, 0);
        ASSERT_NE(ids[i], 0u);
        ASSERT_TRUE(octulip_ecs_set_component(ecs, ids[i], comp.data(), kCSZ));
    }

    // Oversized component: component_size is latched, count stays 0 -> dispatch
    // must take the component_count == 0 early-return guard.
    const uint64_t zero_count_entity = octulip_ecs_create_entity(ecs, 2);
    ASSERT_NE(zero_count_entity, 0u);
    uint8_t small[16]{};
    EXPECT_FALSE(octulip_ecs_set_component(ecs, zero_count_entity, small, 20000));

    OctulipRuntimeHandle rt = octulip_runtime_create(2, false);
    ASSERT_NE(rt, nullptr);
    octulip_runtime_start(rt);

    octulip_ecs_dispatch_system(rt, ecs, 0, kCSZ, &multi_chunk_system);
    octulip_ecs_dispatch_system(rt, ecs, 2, 0, &multi_chunk_system);

    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);

    EXPECT_EQ(g_multi_chunk_components.load(), kN);
    EXPECT_GE(g_multi_chunk_calls.load(), 3u);
    EXPECT_LE(g_multi_chunk_max.load(), 102u);

    octulip_ecs_destroy_registry(ecs);
    octulip_engine_destroy(eng);
}

TEST(CApi, CoreEngineConfigFlagPermutations) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    // All optional flags enabled; zero slab count/threads and null path use defaults;
    // idle_policy == 0 (Hot).
    OctulipCoreEngineConfig hot{};
    hot.requested_workers           = 1;
    hot.initial_slab_banks_per_pool = 0;
    hot.enable_crash_protection     = 1;
    hot.enable_rt_guard             = 1;
    hot.boost_worker_priority       = 1;
    hot.idle_policy                 = 0;
    hot.duckdb_path                 = nullptr;
    hot.duckdb_threads              = 0;
    OctulipCoreEngineHandle hot_engine = octulip_core_engine_create(&hot);
    ASSERT_NE(hot_engine, nullptr);
    octulip_core_engine_destroy(hot_engine);

    // All optional flags disabled; empty db path and 2 threads; idle_policy == 2 (Eco).
    OctulipCoreEngineConfig eco{};
    eco.requested_workers           = 1;
    eco.initial_slab_banks_per_pool = 1;
    eco.enable_crash_protection     = 0;
    eco.enable_rt_guard             = 0;
    eco.boost_worker_priority       = 0;
    eco.idle_policy                 = 2;
    eco.duckdb_path                 = "";
    eco.duckdb_threads              = 2;
    OctulipCoreEngineHandle eco_engine = octulip_core_engine_create(&eco);
    ASSERT_NE(eco_engine, nullptr);
    octulip_core_engine_destroy(eco_engine);

    // Invalid idle_policy and auto workers fall back to Adaptive/default behavior.
    OctulipCoreEngineConfig invalid{};
    invalid.requested_workers           = 0;
    invalid.initial_slab_banks_per_pool = 1;
    invalid.enable_crash_protection     = 0;
    invalid.enable_rt_guard             = 0;
    invalid.boost_worker_priority       = 1;
    invalid.idle_policy                 = 9;
    invalid.duckdb_path                 = ":memory:";
    invalid.duckdb_threads              = 1;
    OctulipCoreEngineHandle invalid_engine = octulip_core_engine_create(&invalid);
    ASSERT_NE(invalid_engine, nullptr);
    octulip_core_engine_destroy(invalid_engine);
}

TEST(CApi, RuntimeWaitIdleTimeoutAndCompletion) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    g_idle_gate_entered.store(0);
    g_idle_gate_open.store(false);
    g_runtime_task_count.store(0);

    OctulipRuntimeHandle rt = octulip_runtime_create(1, false);
    ASSERT_NE(rt, nullptr);
    octulip_runtime_start(rt);

    octulip_runtime_submit(rt, idle_blocker_task, nullptr, 0);
    for (int i = 0; i < 100000 && g_idle_gate_entered.load() == 0; ++i) {
        std::this_thread::yield();
    }
    ASSERT_EQ(g_idle_gate_entered.load(), 1u);

    octulip_runtime_submit(rt, runtime_test_task, nullptr, 0);
    EXPECT_EQ(octulip_runtime_wait_idle(rt, 1000), 0);

    g_idle_gate_open.store(true);
    EXPECT_EQ(octulip_runtime_wait_idle(rt, 2000000000ull), 1);
    for (int i = 0; i < 100000 && g_runtime_task_count.load() == 0; ++i) {
        std::this_thread::yield();
    }
    EXPECT_EQ(g_runtime_task_count.load(), 1u);

    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);
}

TEST(CApi, CoreEngineSubmitAndWaitIdleTimeout) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    g_idle_gate_entered.store(0);
    g_idle_gate_open.store(false);
    g_runtime_task_count.store(0);

    OctulipCoreEngineConfig cfg{};
    cfg.requested_workers           = 1;
    cfg.initial_slab_banks_per_pool = 1;
    cfg.enable_crash_protection     = 0;
    cfg.enable_rt_guard             = 0;
    cfg.boost_worker_priority       = 0;
    cfg.idle_policy                 = 1;
    cfg.duckdb_path                 = ":memory:";
    cfg.duckdb_threads              = 1;

    OctulipCoreEngineHandle engine = octulip_core_engine_create(&cfg);
    ASSERT_NE(engine, nullptr);

    octulip_core_engine_submit(engine, idle_blocker_task, nullptr, 0);
    for (int i = 0; i < 100000 && g_idle_gate_entered.load() == 0; ++i) {
        std::this_thread::yield();
    }
    ASSERT_EQ(g_idle_gate_entered.load(), 1u);

    octulip_core_engine_submit(engine, runtime_test_task, nullptr, 0);
    EXPECT_EQ(octulip_core_engine_wait_idle(engine, 1000), 0);

    g_idle_gate_open.store(true);
    EXPECT_EQ(octulip_core_engine_wait_idle(engine, 2000000000ull), 1);
    for (int i = 0; i < 100000 && g_runtime_task_count.load() == 0; ++i) {
        std::this_thread::yield();
    }
    EXPECT_EQ(g_runtime_task_count.load(), 1u);

    octulip_core_engine_destroy(engine);
}

TEST(CApi, EcsDispatchDefensiveGuardBranches) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);
    OctulipRuntimeHandle rt = octulip_runtime_create(2, false);
    ASSERT_NE(rt, nullptr);
    octulip_runtime_start(rt);

    auto* registry = static_cast<octulip::ecs::OctahedralRegistry*>(ecs);
    const uint8_t comp[12]{};

    // L506: arena exists but component_size == 0.
    const uint64_t e7 = octulip_ecs_create_entity(ecs, 7);
    ASSERT_NE(e7, 0u);
    g_dispatch_guard_calls.store(0);
    octulip_ecs_dispatch_system(rt, ecs, 7, 0, dispatch_guard_system);
    EXPECT_EQ(g_dispatch_guard_calls.load(), 0u);

    // L506: component_size latched (>0) but component_count == 0.
    EXPECT_FALSE(octulip_ecs_set_component(
        ecs, e7, comp, static_cast<uint32_t>(octulip::core::BankPayload::USABLE_DATA_SIZE + 1)));
    octulip_ecs_dispatch_system(rt, ecs, 7, 0, dispatch_guard_system);
    EXPECT_EQ(g_dispatch_guard_calls.load(), 0u);

    // L511: per_bank == 0 while count > 0.
    const uint64_t e4 = octulip_ecs_create_entity(ecs, 4);
    ASSERT_NE(e4, 0u);
    ASSERT_TRUE(octulip_ecs_set_component(ecs, e4, comp, sizeof(comp)));
    auto* arena4 = const_cast<octulip::ecs::OctahedralRegistry::ComponentArena*>(
        registry->arena(4));
    ASSERT_NE(arena4, nullptr);
    arena4->component_size = static_cast<uint32_t>(octulip::core::BankPayload::USABLE_DATA_SIZE + 1);
    g_dispatch_guard_calls.store(0);
    octulip_ecs_dispatch_system(rt, ecs, 4, 0, dispatch_guard_system);
    EXPECT_EQ(g_dispatch_guard_calls.load(), 0u);
    arena4->component_size = sizeof(comp);

    // L528: num_tasks == 0 with count > 0 and no banks.
    const uint64_t e5 = octulip_ecs_create_entity(ecs, 5);
    ASSERT_NE(e5, 0u);
    ASSERT_TRUE(octulip_ecs_set_component(ecs, e5, comp, sizeof(comp)));
    auto* arena5 = const_cast<octulip::ecs::OctahedralRegistry::ComponentArena*>(
        registry->arena(5));
    ASSERT_NE(arena5, nullptr);
    auto saved_banks = arena5->banks;
    ASSERT_FALSE(saved_banks.empty());
    arena5->banks.clear();
    g_dispatch_guard_calls.store(0);
    octulip_ecs_dispatch_system(rt, ecs, 5, 0, dispatch_guard_system);
    EXPECT_EQ(g_dispatch_guard_calls.load(), 0u);
    arena5->banks = std::move(saved_banks);

    // L522/L545: extra unused bank trips the rem == 0 break in both loops.
    const uint64_t e6 = octulip_ecs_create_entity(ecs, 6);
    ASSERT_NE(e6, 0u);
    ASSERT_TRUE(octulip_ecs_set_component(ecs, e6, comp, sizeof(comp)));
    auto* arena6 = const_cast<octulip::ecs::OctahedralRegistry::ComponentArena*>(
        registry->arena(6));
    ASSERT_NE(arena6, nullptr);
    arena6->banks.push_back(arena6->banks.front());
    g_dispatch_guard_calls.store(0);
    octulip_ecs_dispatch_system(rt, ecs, 6, sizeof(comp), dispatch_guard_system);
    EXPECT_EQ(g_dispatch_guard_calls.load(), 1u);
    arena6->banks.pop_back();

    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);
    octulip_ecs_destroy_registry(ecs);
    octulip_engine_destroy(eng);
}

TEST(CApi, CoreEngineSummaryLockAndArenaFlags) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipCoreEngineConfig cfg{};
    cfg.requested_workers           = 1;
    cfg.initial_slab_banks_per_pool = 1;
    cfg.enable_crash_protection     = 0;
    cfg.enable_rt_guard             = 0;
    cfg.boost_worker_priority       = 0;
    cfg.idle_policy                 = 1;
    cfg.duckdb_path                 = ":memory:";
    cfg.duckdb_threads              = 1;

    OctulipCoreEngineHandle engine = octulip_core_engine_create(&cfg);
    ASSERT_NE(engine, nullptr);

    OctulipTelemetrySummary out{};
    ASSERT_TRUE(octulip_core_engine_get_summary(engine, 4, &out));
    EXPECT_EQ(out.arena_backed, 1);

    auto* impl = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    impl->pinned_arena().emergency_release();
    ASSERT_TRUE(impl->memory_supervisor().initialize());

    OctulipTelemetrySummary released{};
    ASSERT_TRUE(octulip_core_engine_get_summary(engine, 4, &released));
    EXPECT_EQ(released.memory_locked, 0);
    EXPECT_EQ(released.arena_backed, 0);

    octulip_core_engine_destroy(engine);
}

TEST(CApi, CoreEngineCreateInitializeFailure) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipCoreEngineConfig cfg{};
    cfg.requested_workers           = 1;
    cfg.initial_slab_banks_per_pool = 1;
    cfg.enable_crash_protection     = 0;
    cfg.enable_rt_guard             = 0;
    cfg.duckdb_path                 = "__octulip_missing_dir_capi__/db.duckdb";
    cfg.duckdb_threads              = 1;
    EXPECT_EQ(octulip_core_engine_create(&cfg), nullptr);
}
