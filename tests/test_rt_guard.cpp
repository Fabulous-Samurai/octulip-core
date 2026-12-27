// ============================================================================
// tests/test_rt_guard.cpp — v1.9.0 RT Guard doğrulaması (r2)
//
// r2 FIX: ProbeEnvironmentConsistency'deki "SMT varsa logical >= 2*physical"
// kuralı YALNIZCA homojen SMT sistemlerinde geçerlidir. Hibrit sistemlerde
// SMT yalnızca P-core'lardadır: logical = P*2 + E_tipi*1. Kanıt (255U):
// 2P(SMT'li)+8E+2LPE -> physical=12, logical=14, e_class0=10 (Windows
// EfficiencyClass=0, E-core+LP-E toplamını verir — fingerprint ile ölçüldü).
// Yeni kurallar: hibrit+smt kombinasyonu ayrı doğrulanır.
//
// Test edilen sözleşmeler (ortam bağımsız — güç modu/topoloji fark etmez):
//   process/thread enter-exit zinciri, env tutarlılık ilişkileri,
//   clock teşhisi verdict-bayrak tutarlılığı, fingerprint JSON şeması,
//   duvar saati monotonluğu.
// ============================================================================

#include <gtest/gtest.h>
#include "../c_api/octulip_rt.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <string>
#include <thread>

TEST(RtGuard, ProcessEnterExit) {
    EXPECT_EQ(octulip_rt_process_enter(), 0);
    EXPECT_EQ(octulip_rt_process_enter(), 0); // idempotent
    octulip_rt_process_exit();
    octulip_rt_process_exit();
    EXPECT_EQ(octulip_rt_process_enter(), 0); // diğer testler için açık kalsın
}

TEST(RtGuard, ThreadEnterExitWithCoreHint) {
    EXPECT_EQ(octulip_rt_thread_enter(1), 0);
    octulip_rt_thread_exit();

    EXPECT_EQ(octulip_rt_thread_enter(OCTULIP_RT_NO_CORE), 0);
    octulip_rt_thread_exit();

    const int32_t rc = octulip_rt_thread_enter(63);
    if (rc != 0) {
        GTEST_SKIP() << "core 63 bu makinede yok (beklenen davranis: -1)";
    }
    octulip_rt_thread_exit();
}

TEST(RtGuard, ProbeEnvironmentConsistency) {
    OctulipRtEnvironment env{};
    ASSERT_EQ(octulip_rt_probe_environment(&env), 0);

    // --- Evrensel tutarlılık ilişkileri ---
    EXPECT_GE(env.logical_cores, 1u);
    EXPECT_GE(env.physical_cores, 1u);
    EXPECT_GE(env.logical_cores, env.physical_cores)
        << "mantıksal < fiziksel imkânsız (her fiziksel en az 1 mantıksal üretir)";

    // --- Homojen SMT kuralı: yalnızca hybrid DEĞİLSE geçerli ---
    if (env.smt_present && !env.hybrid) {
        EXPECT_GE(env.logical_cores, env.physical_cores * 2u)
            << "homojen sistemde SMT var ama logical < 2*physical?";
    }

    // --- Hibrit kuralları (r2: SMT orantısı burada GEÇERSİZDİR) ---
    if (env.hybrid) {
        EXPECT_GE(env.e_core_count, 1u) << "hibrit ama E-tipi çekirdek yok?";
        EXPECT_LT(env.e_core_count, env.physical_cores)
            << "tüm çekirdekler E-tipi olamaz (P yoksa hybrid sınıfı yoktur)";
        // Hibrit + SMT: logical toplamı fiziksel toplamla tutarlı olmalı
        // (P'ler 2, E-tipi 1 mantıksal üretir; alt sınır):
        EXPECT_GE(env.logical_cores, env.physical_cores)
            << "hibrit sistemde logical >= physical hâlâ zorunlu";
        if (env.smt_present) {
            // En az BAZI fiziksel çekirdekler 2 mantıksal üretiyor:
            EXPECT_GE(env.logical_cores, env.physical_cores + 1u)
                << "SMT var ama logical fiziksel+1'den bile küçük";
        }
    } else {
        EXPECT_EQ(env.e_core_count, 0u) << "hibrit değil ama E-tipi sayıldı?";
    }

    // TSC kalibrasyonu makul bantta:
    EXPECT_GT(env.ns_per_tick, 0.01);
    EXPECT_LT(env.ns_per_tick, 10.0);

    // Power API raporlama alanı (WSL2 / bazı Linux ortamlarda 0 dönebilir):
    if (env.freq_ratio_api == 0.0) {
        GTEST_SKIP() << "Power API freq_ratio_api bu ortamda raporlanmiyor (0.0)";
    } else {
        EXPECT_LT(env.freq_ratio_api, 10.0);
    }

    // 255U profili (varsa bilgi — katı değil):
    if (env.hybrid && env.logical_cores == 14 && env.physical_cores == 12) {
        GTEST_SUCCEED() << "255U profili: 2P(SMT)+8E+2LPE; e_class0="
                        << env.e_core_count << " (8E+2LPE bekleniyor)";
    }
}

TEST(RtGuard, ClockDiagnosisVerdictConsistency) {
    uint64_t start = 0;
    ASSERT_EQ(octulip_rt_clock_begin(&start), 0);
    EXPECT_GT(start, 0u);

    std::atomic<uint64_t> work{0};
    for (int i = 0; i < 1000; ++i) work.fetch_add(1, std::memory_order_relaxed);

    uint64_t end = 0;
    OctulipRtDiagnosis diag{};
    ASSERT_EQ(octulip_rt_clock_end(start, &end, &diag), 0);
    EXPECT_GT(end, 0u);

    const std::string v(diag.verdict);
    EXPECT_TRUE(v == "nominal" || v == "ramp-boosted" || v == "frequency-capped")
        << "bilinmeyen verdict: " << diag.verdict;

    if (v == "nominal") {
        EXPECT_EQ(diag.ramp_detected, 0);
        EXPECT_EQ(diag.cap_detected, 0);
    } else if (v == "ramp-boosted") {
        EXPECT_EQ(diag.ramp_detected, 1);
        EXPECT_EQ(diag.cap_detected, 0);
    } else {
        EXPECT_EQ(diag.ramp_detected, 0);
        EXPECT_EQ(diag.cap_detected, 1);
    }
    EXPECT_FALSE(diag.ramp_detected && diag.cap_detected)
        << "ramp ve cap aynı anda olamaz (karşılıklı ayrık)";
}

TEST(RtGuard, FingerprintJsonSchema) {
    char buf[1024];
    const int32_t n = octulip_rt_fingerprint_json(buf, sizeof(buf));
    ASSERT_GT(n, 0);
    ASSERT_LT(static_cast<size_t>(n), sizeof(buf));

    const std::string json(buf, static_cast<size_t>(n));
    EXPECT_EQ(json.front(), '{');
    EXPECT_EQ(json.back(), '}');

    const char* keys[] = {
        "\"cores\":", "\"physical\":", "\"hybrid\":", "\"e_cores\":", "\"smt\":",
        "\"ns_per_tick\":", "\"freq_ratio_api\":",
        "\"ovh_start\":", "\"ovh_end\":", "\"freq\":\""
    };
    for (const char* k : keys) {
        EXPECT_NE(json.find(k), std::string::npos)
            << "zorunlu anahtar eksik: " << k << "\nJSON: " << json;
    }

    EXPECT_TRUE(json.find("\"freq\":\"nominal\"") != std::string::npos ||
                json.find("\"freq\":\"ramp-boosted\"") != std::string::npos ||
                json.find("\"freq\":\"frequency-capped\"") != std::string::npos)
        << "freq geçersiz:\n" << json;

    GTEST_LOG_(INFO) << "fingerprint: " << json;
}

TEST(RtGuard, NowNsMonotonic) {
    const uint64_t t0 = octulip_rt_now_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const uint64_t t1 = octulip_rt_now_ns();

    EXPECT_GT(t0, 0u);
    EXPECT_GT(t1, t0);
    const uint64_t elapsed = t1 - t0;
    EXPECT_GT(elapsed, 1'000'000ull);
    EXPECT_LT(elapsed, 1'000'000'000ull);
}

TEST(RtGuard, NullPointerArguments) {
    EXPECT_EQ(octulip_rt_probe_environment(nullptr), -1);
    EXPECT_EQ(octulip_rt_clock_begin(nullptr), -1);

    uint64_t end = 0;
    OctulipRtDiagnosis diag{};
    EXPECT_EQ(octulip_rt_clock_end(0, nullptr, &diag), -1);
    EXPECT_EQ(octulip_rt_clock_end(0, &end, nullptr), -1);
    EXPECT_EQ(octulip_rt_clock_end(0, nullptr, nullptr), -1);
    EXPECT_EQ(end, 0u);
    EXPECT_EQ(diag.verdict[0], '\0');

    EXPECT_EQ(octulip_rt_fingerprint_json(nullptr, 128), -1);
}

TEST(RtGuard, ClockEndVerdictBranches) {
    // start low + end low => nominal
    uint64_t end_nominal = 0;
    OctulipRtDiagnosis diag_nominal{};
    ASSERT_EQ(octulip_rt_clock_end(0, &end_nominal, &diag_nominal), 0);
    EXPECT_STREQ(diag_nominal.verdict, "nominal");
    EXPECT_EQ(diag_nominal.ramp_detected, 0);
    EXPECT_EQ(diag_nominal.cap_detected, 0);

    // start high + measured end low => ramp-boosted
    uint64_t end_ramp = 0;
    OctulipRtDiagnosis diag_ramp{};
    ASSERT_EQ(octulip_rt_clock_end(std::numeric_limits<uint64_t>::max(),
                                   &end_ramp, &diag_ramp), 0);
    EXPECT_STREQ(diag_ramp.verdict, "ramp-boosted");
    EXPECT_EQ(diag_ramp.ramp_detected, 1);
    EXPECT_EQ(diag_ramp.cap_detected, 0);
}

TEST(RtGuard, FingerprintJsonInvalidArguments) {
    char buf[1024];
    std::memset(buf, 0x5A, sizeof(buf));

    // cap == 0 rejected before touching the buffer
    EXPECT_EQ(octulip_rt_fingerprint_json(buf, 0), -1);
    EXPECT_EQ(static_cast<unsigned char>(buf[0]), 0x5Au);

    // valid pointer but insufficient buffer => -2
    char tiny[1] = {'X'};
    EXPECT_EQ(octulip_rt_fingerprint_json(tiny, sizeof(tiny)), -2);
    EXPECT_EQ(tiny[0], '\0');

    // boundary: exact-fit-ish too small still rejected
    char small[8] = {};
    EXPECT_EQ(octulip_rt_fingerprint_json(small, sizeof(small)), -2);
}
