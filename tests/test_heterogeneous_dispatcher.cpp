#include <gtest/gtest.h>
#include "../gpu/heterogeneous_dispatcher.hpp"
#include <vector>

using namespace octulip::gpu;
using namespace octulip::math;

TEST(HeterogeneousDispatcherTest, CpuFallbackForSmallData) {
    HeterogeneousDispatcher dispatcher(1000); // 1000'in altı CPU'da kalsın

    std::vector<float> x(100, 10.0f), y(100, 0.0f), z(100, 0.0f);
    Vec3SOA soa{x.data(), y.data(), z.data(), 100};

    dispatcher.dispatch(soa, 100);

    // GPU'ya gitmediği için block_count 0 olmalı
    EXPECT_EQ(dispatcher.get_gpu_dispatcher().get_command_buffer().block_count, 0);

    // CPU SIMD (Normalize) çalıştığı için veri normalleştirilmiş olmalı
    // 10, 0, 0 vektörünün normalize edilmiş hali 1, 0, 0 olur
    EXPECT_NEAR(x[0], 1.0f, 1e-4f);
}

TEST(HeterogeneousDispatcherTest, GpuDispatchForLargeData) {
    HeterogeneousDispatcher dispatcher(1000); // 1000'in üstü GPU'ya gitsin

    std::vector<float> x(2048, 10.0f), y(2048, 10.0f), z(2048, 10.0f);
    Vec3SOA soa{x.data(), y.data(), z.data(), 2048};

    dispatcher.dispatch(soa, 2048);

    // GPU'ya gittiği için block_count > 0 olmalı (2048 / 8 = 256 blok)
    EXPECT_EQ(dispatcher.get_gpu_dispatcher().get_command_buffer().block_count, 256);
    EXPECT_TRUE(dispatcher.get_gpu_dispatcher().get_command_buffer().is_dispatched);
}
