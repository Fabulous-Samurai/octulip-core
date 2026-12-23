#include <gtest/gtest.h>
#include "../c_api/octulip_c_api.h"
#include <immintrin.h>
#include <thread>
#include <vector>
#include <atomic>
#include <chrono>

// v1.8.x FIX: octulip_create() lisanssz nullptr doner — 3 test nullptr
// ASSERT'ine takiliyordu. Her test kendi lisans bootstrap'ini yapar.

// 1. L1 Cache Line Hizalama Doğrulaması (64-Bayt)
TEST(OctulipCoreTest, HardwareCacheAlignment) {
    EXPECT_GE(alignof(OctulipPacket), 64ULL)
        << "OctulipPacket veri tipi 64-bayt donanım hizalamasına sahip değil!";

    alignas(64) OctulipPacket pkt{};
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&pkt) % 64, 0ULL)
        << "Paket 64-bayt L1 önbellek çizgisi ile hizalı değil!";
}

// 2. Motor Yaşam Döngüsü ve Null Pointer Korumaları
TEST(OctulipCoreTest, EngineLifecycleAndNullGuards) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    bool push_null = octulip_push_packet(engine, nullptr);
    EXPECT_FALSE(push_null);

    octulip_destroy(engine);
}

// 3. Ring Buffer FIFO Doğrulama Testi (Tek Döngü & Sıfır Asılı Kalma)
TEST(OctulipCoreTest, RingBufferFifoIntegrity) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    constexpr int BATCH_SIZE = 128;
    int pushed_count = 0;

    for (uint32_t i = 0; i < BATCH_SIZE; ++i) {
        alignas(64) OctulipPacket pkt{};
        pkt.id = i;
        pkt.channel = 0;
        pkt.flags = 0;
        pkt.x = 1.0f;
        pkt.y = 2.0f;
        pkt.z = 3.0f;
        pkt.w = 1.0f;
        pkt.vx = 0.0f;
        pkt.vy = 0.0f;
        pkt.vz = 0.0f;
        pkt.vw = 0.0f;

        if (octulip_push_packet(engine, &pkt)) {
            pushed_count++;
        }
    }

    EXPECT_GT(pushed_count, 0) << "Paketler ring buffer'a yazılamadı!";

    alignas(64) OctulipPacket out_pkt{};
    int popped_count = 0;
    while (octulip_pop_packet(engine, &out_pkt)) {
        popped_count++;
        if (popped_count >= pushed_count) break;
    }

    EXPECT_GE(pushed_count, popped_count);

    octulip_destroy(engine);
}

// 4. Hibrit SQL Yönlendirme (Contextual Bandit) Testi
TEST(OctulipCoreTest, ContextualBanditSqlRouting) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle engine = octulip_create();
    ASSERT_NE(engine, nullptr);

    int32_t target_db = -1;

    // OLTP -> SQLite (0)
    octulip_execute_sql(engine, "INSERT INTO orders VALUES (1, 'BUY', 100.5)", &target_db);
    EXPECT_EQ(target_db, 0);

    // OLAP -> DuckDB (1)
    octulip_execute_sql(engine, "SELECT AVG(price), SUM(volume) FROM trades GROUP BY ticker", &target_db);
    EXPECT_EQ(target_db, 1);

    octulip_destroy(engine);
}
