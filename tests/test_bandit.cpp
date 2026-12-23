#include <gtest/gtest.h>
#include "../c_api/octulip_ai.h"
#include <vector>
#include <cmath>

// 1) Determinizm: aynı seed → aynı seçim dizisi
TEST(Bandit, DeterministicChoices) {
    auto* a = octulip_ai_bandit_create(4, 8, 2.0, 42);
    auto* b = octulip_ai_bandit_create(4, 8, 2.0, 42);
    ASSERT_NE(a, nullptr);
    ASSERT_NE(b, nullptr);
    std::vector<float> ctx(8, 0.5f);
    for (int i = 0; i < 100; ++i) {
        EXPECT_EQ(octulip_ai_bandit_choose(a, ctx.data()),
                  octulip_ai_bandit_choose(b, ctx.data()));
    }
    octulip_ai_bandit_destroy(a);
    octulip_ai_bandit_destroy(b);
}

// 2) Öğrenme: kol 1 sabit %90 ödül, kol 0 sabit %10 — 500 turda kol 1'e yaslanmalı
TEST(Bandit, LearnsBetterArm) {
    auto* h = octulip_ai_bandit_create(2, 4, 2.0, 7);
    ASSERT_NE(h, nullptr);
    std::vector<float> ctx(4, 1.0f);
    int arm1_count = 0;
    for (int t = 0; t < 500; ++t) {
        const int32_t arm = octulip_ai_bandit_choose(h, ctx.data());
        const double reward = (arm == 1) ? 0.9 : 0.1;
        if (arm == 1) ++arm1_count;
        octulip_ai_bandit_update(h, arm, ctx.data(), reward);
    }
    EXPECT_GT(arm1_count, 400) << "bandit iyi kolu öğrenemedi (seçim: " << arm1_count << "/500)";
    octulip_ai_bandit_destroy(h);
}

// 3) Null guard
TEST(Bandit, NullGuards) {
    EXPECT_EQ(octulip_ai_bandit_create(0, 4, 2.0, 1), nullptr);
    EXPECT_EQ(octulip_ai_bandit_create(65, 4, 2.0, 1), nullptr);
    EXPECT_EQ(octulip_ai_bandit_create(2, 0, 2.0, 1), nullptr);
    EXPECT_EQ(octulip_ai_bandit_create(2, 33, 2.0, 1), nullptr);
    EXPECT_EQ(octulip_ai_bandit_choose(nullptr, nullptr), -1);
    EXPECT_EQ(octulip_ai_bandit_update(nullptr, 0, nullptr, 1.0), -1);
}

// 4) Sınır: maksimum boyut çalışmalı
TEST(Bandit, MaxSizeWorks) {
    auto* h = octulip_ai_bandit_create(64, 32, 1.0, 1);
    ASSERT_NE(h, nullptr);
    std::vector<float> ctx(32, 0.25f);
    const int32_t arm = octulip_ai_bandit_choose(h, ctx.data());
    EXPECT_GE(arm, 0);
    EXPECT_LT(arm, 64);
    octulip_ai_bandit_destroy(h);
}
