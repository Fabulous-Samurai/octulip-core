#include <gtest/gtest.h>
#include "../c_api/octulip_c_api.h"
#include <vector>
#include <atomic>

TEST(V140ConsolidationTest, FullSystemIntegration) {
    // 1. Lisans Doğrula ve Çekirdeği Başlat
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle ctx = octulip_create();
    ASSERT_NE(ctx, nullptr);

    OctulipEngineHandle eng = octulip_engine_create();
    ASSERT_NE(eng, nullptr);
    ASSERT_TRUE(octulip_engine_init(eng));

    OctulipRuntimeHandle rt = octulip_runtime_create(8, true);
    ASSERT_NE(rt, nullptr);
    octulip_runtime_start(rt);

    // 2. SIMD Matematik Testi (1000 vektörü dönüştür)
    std::vector<float> aos_data(1000 * 3, 1.0f);
    OctulipMat4 mat = {{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}};
    octulip_math_batch_transform_aos(mat, aos_data.data(), 1000);
    EXPECT_FLOAT_EQ(aos_data[0], 1.0f);

    // 3. Bloom Filter Entegrasyonu
    OctulipBloomHandle bloom = octulip_bloom_create(0xC0FFEE);
    ASSERT_NE(bloom, nullptr);
    octulip_bloom_add(bloom, 12345);
    EXPECT_TRUE(octulip_bloom_check(bloom, 12345));
    EXPECT_FALSE(octulip_bloom_check(bloom, 99999));
    octulip_bloom_destroy(bloom);

    // 4. GPU Dispatch Entegrasyonu
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL
    OctulipGpuHandle gpu = octulip_gpu_create();
    ASSERT_NE(gpu, nullptr);
    std::vector<float> x(10, 0), y(10, 0), z(10, 0);
    octulip_gpu_prepare(gpu, x.data(), y.data(), z.data(), 10);
    EXPECT_EQ(octulip_gpu_get_block_count(gpu), 2); // 10 eleman = 8+2 (2 blok)
    octulip_gpu_dispatch(gpu);
    octulip_gpu_destroy(gpu);
#else
    EXPECT_EQ(octulip_gpu_create(), nullptr);
    EXPECT_EQ(octulip_gpu_get_block_count(nullptr), 0u);
#endif

    // 5. ECS + Work-Stealing Entegrasyonu
    OctulipEcsHandle ecs = octulip_ecs_create_registry(eng);
    ASSERT_NE(ecs, nullptr);

    uint64_t e1 = octulip_ecs_create_entity(ecs, 0);
    ASSERT_NE(e1, 0);

    float pos[3] = {10.0f, 20.0f, 30.0f};
    EXPECT_TRUE(octulip_ecs_set_component(ecs, e1, pos, sizeof(float) * 3));

    // Sistem Dispatch (ECS üzerinden paralel görev yükle)
    // Eğer bu çağrı deadlock olmadan dönerse, ECS ve Runtime başarıyla entegre olmuş demektir.
    octulip_ecs_dispatch_system(rt, ecs, 0, sizeof(float) * 3,
        [](void*, uint32_t, uint32_t) {
            // Test amaçlı olarak burada bir işlem yapmıyoruz.
            // Sadece fonksiyonun çağrılması ve thread'lerin çakışmadan çalışması yeterli.
        }
    );

    // 6. Telemetri Çek
    OctulipCoreStats stats;
    octulip_get_core_stats(ctx, rt, &stats);
    EXPECT_EQ(stats.active_workers, 8);

    // 7. Temizlik
    octulip_ecs_destroy_registry(ecs);
    octulip_runtime_stop(rt);
    octulip_runtime_destroy(rt);
    octulip_engine_destroy(eng);
    octulip_destroy(ctx);

    SUCCEED() << "Tüm alt sistemler (SIMD, Bloom, GPU, ECS, Runtime) başarıyla entegre çalıştı.";
}
