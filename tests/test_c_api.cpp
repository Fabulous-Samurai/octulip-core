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

#include <atomic>
#include <bit>
#include <cstdint>
#include <vector>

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
