// ============================================================================
// tests/test_octulip_industrial_suite.cpp
//
// Standartlar seviyesinde endustriyel dogrulama paketi (GTest):
//   1. Q4_0 Highway SIMD sayisal dogruluk (FP64 altin referans, cosine > 0.99)
//   2. .symphony v3 mmap bit-birebir logit esitligi + bozuk dosya reddi
//   3. Hot-path SIFIR OS heap tahsisi kaniti (global operator new sayaci)
//   4. Mamba/RWKV-6 recurrent state canlilik + reset_state() determinizmi
//   5. MaestroPetriNet 10.000 adimlik degismez (invariant) fuzz testi
//   6. DuckDB SPSC backpressure tam muhasebe (persisted + dropped == sent)
// ============================================================================

#include <gtest/gtest.h>

#include "runtime/core_runtime_engine.hpp"
#include "ai/bach_engine.hpp"
#include "ai/maestro_petri.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <thread>
#include <vector>

// ----------------------------------------------------------------------------
// Global operator new sayaci (yalnizca hot-path zero-alloc testi aktifken sayar)
// ----------------------------------------------------------------------------
namespace {
thread_local bool g_track_hot_allocs = false;
thread_local uint64_t g_hot_alloc_count = 0;
} // namespace

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define OCTULIP_CUSTOM_NEW_DISABLED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define OCTULIP_CUSTOM_NEW_DISABLED 1
#endif
#endif

#ifndef OCTULIP_CUSTOM_NEW_DISABLED
void* operator new(std::size_t sz) {
    if (g_track_hot_allocs) {
        ++g_hot_alloc_count;
    }
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

[[gnu::noinline]] void operator delete(void* p) noexcept {
    std::free(p);
}

[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}
#endif

// ============================================================================
// 1. Q4_0 Highway SIMD Sayisal Dogruluk & Kosinus Benzerligi
// ============================================================================
TEST(OctulipIndustrialSuite, Q4QuantizationAccuracyAndDeterminism) {
    using namespace octulip::bach;

    std::mt19937 rng(2026);
    std::normal_distribution<float> dist(0.0f, 1.0f);

    constexpr uint32_t kRows = 128;
    constexpr uint32_t kCols = 512;

    std::vector<float> W_f32(kRows * kCols);
    std::vector<float> x(kCols);
    for (float& v : W_f32) v = dist(rng);
    for (float& v : x)     v = dist(rng);

    std::vector<Q4Block> W_q4((kRows * kCols) / 32);
    quantize_f32_to_q4(W_f32.data(), W_q4.data(), W_f32.size());

    std::vector<float> y_q4(kRows, 0.0f);
    hwy_q4_gemv_range(W_q4.data(), x.data(), y_q4.data(), 0, kRows, kCols);

    double dot_xy = 0.0, norm_ref = 0.0, norm_q4 = 0.0;
    for (uint32_t r = 0; r < kRows; ++r) {
        double ref = 0.0;
        for (uint32_t c = 0; c < kCols; ++c) {
            ref += static_cast<double>(W_f32[r * kCols + c]) * static_cast<double>(x[c]);
        }
        ASSERT_TRUE(std::isfinite(y_q4[r])) << "NaN/Inf uretildi satir=" << r;
        dot_xy   += ref * static_cast<double>(y_q4[r]);
        norm_ref += ref * ref;
        norm_q4  += static_cast<double>(y_q4[r]) * static_cast<double>(y_q4[r]);
    }

    const double cosine = dot_xy / (std::sqrt(norm_ref) * std::sqrt(norm_q4));
    EXPECT_GT(cosine, 0.990) << "Q4_0 GEMV kosinus benzerligi dusuk: " << cosine;
}

// ============================================================================
// 2. .symphony v3 mmap Bit-Birebir Esitlik + Bozuk Dosya Reddi
// ============================================================================
TEST(OctulipIndustrialSuite, SymphonyMmapBitExactEquivalenceAndCorruptionGuard) {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    CoreEngineConfig rt_cfg{};
    rt_cfg.enable_rt_guard = false;
    rt_cfg.duckdb.db_path = ":memory:";
    CoreRuntimeEngine rt(rt_cfg);
    ASSERT_TRUE(rt.initialize());

    BachConfig cfg{};
    cfg.vocab_size = 256;
    cfg.d_model    = 256;
    cfg.d_inner    = 512;
    cfg.n_heads    = 8;
    cfg.head_dim   = 32;
    cfg.ffn_hidden = 512;
    cfg.n_layers   = 2;

    const std::string valid_path = "industrial_valid.symphony";
    const std::string bad_path   = "industrial_corrupt.symphony";

    std::vector<float> logits_ram;
    std::vector<float> logits_mmap;

    {
        BachEngine ram_model(rt, cfg);
        ASSERT_TRUE(ram_model.initialize_weights(777));
        ASSERT_TRUE(ram_model.save_symphony(valid_path));

        for (uint32_t tok : {uint32_t('O'), uint32_t('c'), uint32_t('t')}) {
            auto sp = ram_model.step_token_id(tok);
            logits_ram.assign(sp.begin(), sp.end());
        }

        BachEngine mmap_model(rt, cfg);
        ASSERT_TRUE(mmap_model.load_symphony_mmap(valid_path));
        ASSERT_TRUE(mmap_model.is_mmap_backed());

        for (uint32_t tok : {uint32_t('O'), uint32_t('c'), uint32_t('t')}) {
            auto sp = mmap_model.step_token_id(tok);
            logits_mmap.assign(sp.begin(), sp.end());
        }

        // Bozuk/kesik dosya testi
        FILE* fp = std::fopen(bad_path.c_str(), "wb");
        ASSERT_NE(fp, nullptr);
        const uint32_t bad_magic = 0xDEADBEEFu;
        std::fwrite(&bad_magic, sizeof(bad_magic), 1, fp);
        std::fclose(fp);

        BachEngine bad_model(rt, cfg);
        EXPECT_FALSE(bad_model.load_symphony_mmap(bad_path));
    }

    std::remove(valid_path.c_str());
    std::remove(bad_path.c_str());

    ASSERT_EQ(logits_ram.size(), logits_mmap.size());
    float max_diff = 0.0f;
    for (size_t i = 0; i < logits_ram.size(); ++i) {
        ASSERT_TRUE(std::isfinite(logits_ram[i]));
        ASSERT_TRUE(std::isfinite(logits_mmap[i]));
        max_diff = std::max(max_diff, std::fabs(logits_ram[i] - logits_mmap[i]));
    }
    EXPECT_FLOAT_EQ(max_diff, 0.0f) << "RAM ve mmap logitleri bit-birebir esit olmali!";

    rt.shutdown();
}

// ============================================================================
// 3. Hot-Path SIFIR OS Heap Tahsisi Kaniti
// ============================================================================
TEST(OctulipIndustrialSuite, ZeroHeapAllocationOnHotPath) {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    CoreEngineConfig rt_cfg{};
    rt_cfg.enable_rt_guard = false;
    rt_cfg.duckdb.db_path = ":memory:";
    CoreRuntimeEngine rt(rt_cfg);
    ASSERT_TRUE(rt.initialize());

    BachConfig cfg{};
    cfg.vocab_size = 256;
    cfg.d_model    = 256;
    cfg.d_inner    = 512;
    cfg.n_heads    = 8;
    cfg.head_dim   = 32;
    cfg.ffn_hidden = 512;
    cfg.n_layers   = 2;

    BachEngine bach(rt, cfg);
    ASSERT_TRUE(bach.initialize_weights(99));

    // Warmup
    (void)bach.step_token_id('A');

    // Hot-path olcum penceresi: tek bir operator new bile olmamali!
    g_hot_alloc_count = 0;
    g_track_hot_allocs = true;

    for (uint32_t i = 0; i < 16; ++i) {
        auto logits = bach.step_token_id('A' + i);
        (void)bach.sample_top_k(logits, 0.8f, 8);
    }

    g_track_hot_allocs = false;
    const uint64_t allocs = g_hot_alloc_count;

    EXPECT_EQ(allocs, 0ULL) << "Hot-path uzerinde gizli OS heap tahsisi yakalandi: " << allocs;
    rt.shutdown();
}

// ============================================================================
// 4. Recurrent State Canliligi & reset_state() Determinizmi
// ============================================================================
TEST(OctulipIndustrialSuite, RecurrentStateLivenessAndResetDeterminism) {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    CoreEngineConfig rt_cfg{};
    rt_cfg.enable_rt_guard = false;
    rt_cfg.duckdb.db_path = ":memory:";
    CoreRuntimeEngine rt(rt_cfg);
    ASSERT_TRUE(rt.initialize());

    BachConfig cfg{};
    cfg.vocab_size = 256;
    cfg.d_model    = 128;
    cfg.d_inner    = 256;
    cfg.n_heads    = 4;
    cfg.head_dim   = 32;
    cfg.ffn_hidden = 256;
    cfg.n_layers   = 2;

    BachEngine bach(rt, cfg);
    ASSERT_TRUE(bach.initialize_weights(321));

    // Run 1: "X" -> "Z"
    (void)bach.step_token_id('X');
    auto sp1 = bach.step_token_id('Z');
    std::vector<float> run1(sp1.begin(), sp1.end());

    // Run 2: reset -> "X" -> "Z" (ayni olmali)
    bach.reset_state();
    (void)bach.step_token_id('X');
    auto sp2 = bach.step_token_id('Z');
    std::vector<float> run2(sp2.begin(), sp2.end());

    // Run 3: reset -> "Y" -> "Z" (farkli gecmis -> state canliysa logit degismeli)
    bach.reset_state();
    (void)bach.step_token_id('Y');
    auto sp3 = bach.step_token_id('Z');
    std::vector<float> run3(sp3.begin(), sp3.end());

    double diff_same = 0.0, diff_ctx = 0.0;
    for (size_t i = 0; i < run1.size(); ++i) {
        diff_same = std::max(diff_same, static_cast<double>(std::fabs(run1[i] - run2[i])));
        diff_ctx  = std::max(diff_ctx,  static_cast<double>(std::fabs(run1[i] - run3[i])));
    }

    EXPECT_DOUBLE_EQ(diff_same, 0.0) << "reset_state() sonrasi determinizm bozuldu!";
    EXPECT_GT(diff_ctx, 1e-4) << "Mamba/RWKV-6 recurrent state onceki tokeni hatirlamiyor!";

    rt.shutdown();
}

// ============================================================================
// 5. MaestroPetriNet 10.000 Adimlik Invariant Fuzz Testi
// ============================================================================
TEST(OctulipIndustrialSuite, MaestroPetriInvariantsFuzz10k) {
    using namespace octulip::ai;

    MaestroPetriNet maestro;
    std::mt19937 rng(4242);
    std::uniform_real_distribution<float> sdist(-5.0f, 5.0f);
    std::vector<MaestroDecision> in_flight;

    for (int step = 0; step < 10'000; ++step) {
        // Rastgele en fazla 2 havuzu izole et
        const uint8_t iso_a = static_cast<uint8_t>(rng() % 8);
        const uint8_t iso_b = static_cast<uint8_t>(rng() % 8);
        for (uint8_t p = 0; p < 8; ++p) {
            maestro.set_expert_isolated(p, p == iso_a || p == iso_b);
        }

        const bool high_mem = (rng() % 5 == 0);
        maestro.set_memory_pressure(high_mem);

        if ((rng() % 3 == 0) && in_flight.size() < 3) {
            std::array<float, 8> scores{};
            for (float& s : scores) s = sdist(rng);

            const auto dec = maestro.route_token(scores, high_mem ? 3000.0f : 500.0f);
            // Degismez 1: Izole havuza asla yonlendirme yapilmamali
            EXPECT_NE(dec.primary_expert, iso_a);
            EXPECT_NE(dec.primary_expert, iso_b);
            if (dec.active_count == 2) {
                EXPECT_NE(dec.secondary_expert, iso_a);
                EXPECT_NE(dec.secondary_expert, iso_b);
            }
            in_flight.push_back(dec);
        } else if (!in_flight.empty()) {
            const auto dec = in_flight.back();
            in_flight.pop_back();
            maestro.complete_token(dec);
        }

        // Degismez 2: P_IN_FLIGHT her zaman elimizdeki aktif is sayisina esit olmali
        ASSERT_EQ(maestro.marking().tokens[P_IN_FLIGHT], in_flight.size());

        // Degismez 3: Aktif is varken model gecisi ASLA ateslenmemeli
        const MaestroModel target = (maestro.current_model() == MaestroModel::FastA400M)
        ? MaestroModel::DeepMoE
        : MaestroModel::FastA400M;
        const bool switched = maestro.try_switch_model(target);
        if (!in_flight.empty()) {
            EXPECT_FALSE(switched) << "In-flight is varken model gecisi yapildi!";
        }
        if (high_mem && target == MaestroModel::DeepMoE) {
            EXPECT_FALSE(switched) << "RAM basinci varken DeepMoE'ye gecildi!";
        }
    }

    // Kalanlari bosalt ve sifirlandigini dogrula
    while (!in_flight.empty()) {
        maestro.complete_token(in_flight.back());
        in_flight.pop_back();
    }
    EXPECT_EQ(maestro.marking().tokens[P_IN_FLIGHT], 0u);
}

// ============================================================================
// 6. DuckDB SPSC Backpressure Tam Muhasebe (persisted + dropped == sent)
// ============================================================================
TEST(OctulipIndustrialSuite, DuckDBBackpressureExactAccounting) {
    using namespace octulip::storage;

    DuckDBBridgeConfig cfg{};
    cfg.db_path          = ":memory:";
    cfg.memory_limit     = "128MB";
    cfg.duckdb_threads   = 1;
    cfg.ring_capacity    = 512;  // Bilincli kucuk ring -> backpressure zorla
    cfg.flush_batch_size = 128;
    cfg.idle_sleep_ms    = 1;

    DuckDBTelemetryBridge bridge(cfg);
    ASSERT_TRUE(bridge.start());

    constexpr uint64_t kSent = 5'000;
    for (uint64_t i = 0; i < kSent; ++i) {
        TelemetrySample s{};
        s.timestamp_ns   = i + 1;
        s.tasks_executed = i;
        s.p99_latency_us = 1.25f;
        (void)bridge.push_sample(s);
    }

    // stop() kuyrukta kalanlari tamamen flush etmeden donmez
    bridge.stop();

    const uint64_t persisted = bridge.persisted_count();
    const uint64_t dropped   = bridge.dropped_count();

    EXPECT_GT(persisted, 0ULL) << "DuckDB hic satir yazmadi!";
    EXPECT_EQ(persisted + dropped, kSent)
        << "Sessiz veri kaybi! persisted(" << persisted << ") + dropped("
        << dropped << ") != sent(" << kSent << ")";
}
