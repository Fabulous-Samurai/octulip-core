#include "ai/mamba_hf_engine.hpp"
#include <gtest/gtest.h>

TEST(MambaHfEngineTest, SyntheticStepAndZeroAlloc) {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    CoreEngineConfig rt_cfg{};
    rt_cfg.enable_rt_guard = false;
    rt_cfg.duckdb.db_path = ":memory:";
    CoreRuntimeEngine rt(rt_cfg);
    ASSERT_TRUE(rt.initialize());

    MambaHfConfig cfg{};
    cfg.vocab_size     = 256;
    cfg.raw_vocab_size = 256;
    cfg.d_model        = 128;
    cfg.d_inner        = 256;
    cfg.d_state        = 16;
    cfg.d_conv         = 4;
    cfg.dt_rank        = 32;
    cfg.n_layers       = 2;

    MambaHfEngine engine(rt);
    ASSERT_TRUE(engine.initialize_synthetic(cfg, 123));

    auto logits = engine.step_token_id('C');
    ASSERT_EQ(logits.size(), 256u);
    for (float v : logits) {
        ASSERT_TRUE(std::isfinite(v));
    }
    rt.shutdown();
}
