#include <gtest/gtest.h>
#include "../gpu/dispatch_kernel.hpp"
#include <vector>

using namespace octulip::gpu;
using namespace octulip::math;

TEST(GpuDispatchTest, PrepareAndDispatch) {
    GpuDispatcher dispatcher;

    // 20 elemanlı sahte bir SOA verisi hazırla (3 blok gerektirecek: 8+8+4)
    std::vector<float> x(20), y(20), z(20);
    for (int i = 0; i < 20; ++i) {
        x[i] = 1.0f * i;
        y[i] = 2.0f * i;
        z[i] = 3.0f * i;
    }

    Vec3SOA soa{x.data(), y.data(), z.data(), 20};

    // 1. Veriyi GPU tamponuna hazırla
    dispatcher.prepare_dispatch(soa, 20);

    const auto& cmd = dispatcher.get_command_buffer();

    // 20 eleman, 8'erli 3 blok gerektirir
    EXPECT_EQ(cmd.block_count, 3);
    EXPECT_EQ(cmd.dispatch_x, 3); // 3 thread group
    EXPECT_FALSE(cmd.is_dispatched);

    // 2. Dispatch emrini ver
    dispatcher.dispatch();
    EXPECT_TRUE(cmd.is_dispatched);

    // 3. Veri bütünlüğünü kontrol et (İlk bloğun ilk elemanı doğru olmalı)
    EXPECT_FLOAT_EQ(cmd.blocks[0].x[0], 0.0f);
    EXPECT_FLOAT_EQ(cmd.blocks[0].y[0], 0.0f);

    // 8. eleman (0 indeksli 2. bloğun 0. elemanı olmalı)
    EXPECT_FLOAT_EQ(cmd.blocks[1].x[0], 8.0f);
    EXPECT_FLOAT_EQ(cmd.blocks[1].y[0], 16.0f);
}
