#include <gtest/gtest.h>
#include "../ecs/system_dispatcher.hpp"
#include "../ecs/registry.hpp"
#include "../ecs/component_pool.hpp"
#include "../core/work_stealing_runtime.h"
#include "../include/octulip.hpp" // Engine sınıfı için
#include "core/profiler.hpp"

using namespace octulip;
using namespace octulip::ecs;
using namespace octulip::core;

// Test için basit bileşenler
struct Position { float x, y, z; };
struct Velocity { float vx, vy, vz; };

TEST(ECSTest, ParallelWorkStealingDispatch) {
    OCTULIP_PROFILE_BEGIN("octulip_ecs_trace.json");
    constexpr uint32_t WORKERS = 8;
    constexpr size_t ENTITY_COUNT = 1024; // 16KB bank'a sığar

    // 1. TMA Engine ve Supervisor Başlatma
    Engine engine;
    ASSERT_TRUE(engine.init()) << "Engine başlatılamadı!";

    // 2. Registry Oluşturma ve Entity Üretimi
    OctahedralRegistry registry(engine.raw_supervisor());

    for (size_t i = 0; i < ENTITY_COUNT; ++i) {
        (void)registry.create_entity(0); // Pool 0 üzerinde 1024 entity oluştur
    }

    // 3. TMA Bank'larını Alma ve Storage Bağlama
    // Position için Pool 0'ın bankını, Velocity için Pool 1'in bankını kullanalım
    BankPayload* pos_bank = engine.acquire_feed_buffer(0);
    BankPayload* vel_bank = engine.acquire_feed_buffer(1);

    ASSERT_NE(pos_bank, nullptr);
    ASSERT_NE(vel_bank, nullptr);

    BankComponentStorage<Position> pos_storage(pos_bank);
    BankComponentStorage<Velocity> vel_storage(vel_bank);

    // Başlangıç verilerini yaz
    for (size_t i = 0; i < ENTITY_COUNT; ++i) {
        pos_storage.push({0.0f, 0.0f, 0.0f});
        vel_storage.push({1.0f, 2.0f, 3.0f});
    }

    ASSERT_EQ(pos_storage.size(), ENTITY_COUNT);

    // 4. Work-Stealing Runtime Başlatma
    WorkStealingRuntime runtime(WORKERS);
    runtime.start();

    // 5. PARALEL SİSTEM: Pos += Vel
    // 1024 objeyi 256'lık 4 parçaya bölecek ve 8 çekirdeğe dağıtacak
    SystemDispatcher::execute_soa_system_parallel<Position, Velocity>(
        runtime, pos_storage, vel_storage,
        [](std::span<Position> pos, std::span<Velocity> vel) {
            // Her çekirdek buradaki 256 objeyi işleyecek
            for (size_t i = 0; i < pos.size(); ++i) {
                pos[i].x += vel[i].vx;
                pos[i].y += vel[i].vy;
                pos[i].z += vel[i].vz;
            }
        },
        256 // Chunk size
    );

    runtime.stop();

    // 6. Doğrulama
    // İlk ve son objenin pozisyonu doğru güncellendi mi?
    EXPECT_FLOAT_EQ(pos_storage.get(0).x, 1.0f);
    EXPECT_FLOAT_EQ(pos_storage.get(0).y, 2.0f);
    EXPECT_FLOAT_EQ(pos_storage.get(0).z, 3.0f);

    EXPECT_FLOAT_EQ(pos_storage.get(ENTITY_COUNT - 1).x, 1.0f);
    EXPECT_FLOAT_EQ(pos_storage.get(ENTITY_COUNT - 1).y, 2.0f);
    EXPECT_FLOAT_EQ(pos_storage.get(ENTITY_COUNT - 1).z, 3.0f);

    OCTULIP_PROFILE_END();
}
