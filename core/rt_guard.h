#pragma once
// ============================================================================
// core/rt_guard.h — v1.9.0 RT Guard çekirdeği
//
// AMAÇ: Müşteri makinesinde determinizm önkoşullarını tek API'de toplamak.
// Geliştirme sürecinde öğrendiğimiz her şey burada ürünleşiyor:
//
//   1) POWER API YANILTMASI: CallNtPowerInformation(CurrentMhz) Intel Speed
//      Shift'te gerçek çekirdek saatini vermez. Gerçek frekans proxy'si
//      clock-ovh'dır (rdtscp+lfence çiftinin TSC-tick maliyeti — çekirdek
//      frekansı ile TSC referans saatinin oranı). Bu modül her iki sinyali
//      de toplayıp fingerprint'e yazar; yorumlu (interpretation) alan
//      gerçek teşhisi verir.
//
//   2) RAMPA vs CAP: Başlangıç ovh yüksek, son ovh düşük = rampa (geçer).
//      Her ikisi yüksek = kalıcı cap (politika/DTT/termal). İkisi ayrı
//      alanlarda raporlanır.
//
//   3) ARKA PLAN YÜKÜ: Soğuk başlangıçta ölçülen p50, ısınmış p50'den
//      10x sapabilir. Warmup'lı ve warmup'sız ölçümler ayrı tutulur.
//
// Kullanım deseni (müşteri / benchmark / RT Guard sprint testleri):
//   rtg::Environment env = rtg::probe();            // 1 sefer, ~200ms
//   rtg::ClockSession clk = rtg::clock_session();   // ölçüm oturumu
//   ... ölçümler ...
//   rtg::fingerprint_json(env, clk) -> müşteriye gönderilecek rapor
// ============================================================================

#pragma region includes

#include "config.hpp"        // octulip::core::cpu_relax (canonical pause)

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
    #include "win_compat.h"  // windows.h + intrinsic uyum katmanı
    #include <powrprof.h>
#endif

#pragma endregion

namespace octulip::rt {

// ===========================================================================
// Sabitler — WCET harness ile AYNI eşikler (tek kaynak: kanıtlı değerler)
// ===========================================================================

// clock-ovh eşikleri (TSC tick). Kanıt bantları (30+ koşu):
//   nominal: 46-110 | ramp geçişi: 120-180 | kalıcı cap: 198-295+
inline constexpr uint64_t kOvhNominalMax = 150;   // üstü = şüpheli
inline constexpr uint64_t kOvhCapMin     = 180;   // üstü = cap olarak kabul

// Frekans oranı (power API; SADECE rapor amaçlı, teşhis değil)
inline constexpr double kFreqRatioSuspect = 0.70;

// ===========================================================================
// Environment — statik ortam parmak izi (bir kez ölçülür)
// ===========================================================================
struct Environment {
    // CPU kimliği
    uint32_t logical_cores   = 0;
    uint32_t physical_cores  = 0;
    bool     hybrid          = false;
    uint32_t e_core_count    = 0;
    bool     smt_present     = false;

    // TSC kalibrasyonu
    double   ns_per_tick     = 0.0;   // warmup'lı ölçüm

    // Power API raporu (teşhis DEĞİL — fingerprint'e ham yazılır)
    double   freq_ratio_api  = 1.0;
    uint32_t max_mhz_api     = 0;
    uint32_t cur_mhz_api     = 0;

    // Windows platform
    bool     high_priority_class = false;
    bool     mmcss_active        = false;

    std::array<char, 64> cpu_name = {};            // registry'den, boş kalabilir
};

// ===========================================================================
// ClockSession — clock-ovh tabanlı gerçek frekans teşhisi
// ===========================================================================
struct ClockSession {
    uint64_t ovh_start_ticks = 0;   // oturum başı (warmup sonrası)
    uint64_t ovh_end_ticks   = 0;   // oturum sonu
    uint64_t ovh_min_ticks   = 0;   // oturum içi minimum (en sıcak an)

    // YORUMLU ALANLAR (gerçek teşhis):
    bool     ramp_detected   = false; // başı yüksek, sonu düşük
    bool     cap_detected    = false; // her ikisi de yüksek
    bool     nominal         = false; // başlangıç zaten düşük

    // Teşhis metni (fingerprint'e girer)
    std::array<char, 128> diagnosis = {};
};

// ===========================================================================
// BackoffSession — arka plan yükü teşhisi (percentil tabanlı)
// ===========================================================================
struct BackoffProbe {
    uint64_t pause_p50_ns = 0;
    uint64_t pause_p99_ns = 0;
    uint64_t pause_max_ns = 0;
    size_t   samples      = 0;
};

// ===========================================================================
// API
// ===========================================================================

// Ortam parmak izi (bir kez çağrılır; ~200ms kalibrasyon içerir)
Environment probe_environment();

// clock-ovh oturumu: başta bir warmup yapar, başlangıç ovh'sini ölçer
ClockSession clock_session_begin();
// oturum sonunda çağır — son ovh + rampa/cap teşhisi
void         clock_session_end(ClockSession& s);

// Arka plan yükü örnekleme (10000 pause, percentil)
BackoffProbe probe_backoff();

// Kombine fingerprint JSON (müşteriye ekin, destek talebinde isteyin)
// Not: statik buffer döner — thread-safety için tek thread'de kullanın.
const char* fingerprint_json(const Environment& env, const ClockSession& clk);

} // namespace octulip::rt
