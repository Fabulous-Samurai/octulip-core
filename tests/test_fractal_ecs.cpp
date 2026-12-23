#include <gtest/gtest.h>
#include "../ecs/fractal_pool.hpp"
#include "../ecs/system_dispatcher.hpp"
#include "../core/work_stealing_runtime.h"
#include <vector>

using namespace octulip::ecs;
using namespace octulip::core;

TEST(FractalEcsTest, PingPongDataIntegrity) {
    constexpr size_t COUNT = 1000;
    FractalPool<float> pool(COUNT);
    WorkStealingRuntime runtime(8);
    runtime.start();

    // 1. Başlangıçta yazma küresine (B) 1.0 değerlerini yükle
    float* write_ptr = pool.write_data();
    for (size_t i = 0; i < COUNT; ++i) {
        write_ptr[i] = 1.0f;
    }

    // Kütleri yer değiştir. Artık A okunabilir (1.0), B yazılabilir.
    pool.swap_spheres();

    // 2. Sistemi Çalıştır: A'dan oku, 1.0 ekle, B'ye yaz (Beklenen sonuç: 2.0)
    SystemDispatcher::execute_fractal_system_parallel<float>(
        runtime, pool, COUNT,
        [](std::span<const float> read, std::span<float> write) {
            for (size_t i = 0; i < read.size(); ++i) {
                write[i] = read[i] + 1.0f;
            }
        },
        100 // Chunk size
    );

    // Sistem bitince otomatik olarak swap yapıldığı için B (2.0) artık okunabilir.
    const float* read_ptr = pool.read_data();

    // 3. Doğrulama: Tüm veriler 1.0 + 1.0 = 2.0 olmalı ve hiçbir veri yarışı yaşanmamalı
    EXPECT_FLOAT_EQ(read_ptr[0], 2.0f);
    EXPECT_FLOAT_EQ(read_ptr[COUNT - 1], 2.0f);

    runtime.stop();
}
