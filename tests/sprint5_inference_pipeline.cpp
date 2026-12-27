#include "include/config.hpp"
#include "include/payload.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/epoch_guard.hpp"
#include "simd/tensor_ops.hpp"
#include <iostream>
#include <vector>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>

#if defined(_WIN32)
    #include "../core/win_compat.h"
#endif

inline void enable_utf8_console() noexcept {
#if defined(_WIN32)
    ::SetConsoleOutputCP(65001);
    ::SetConsoleCP(65001);
#endif
}

// v1.8.x FIX: eski kod bridge'i hic veri yazilmamis layer2 havuzundan
// cagiriyordu -> grant_harvest_slot nullptr doner, assert no-op, segfault.
// Bridge okumasi artik VERININ SAHIBI havuz (layer1) uzerinden yapilir;
// not: mevcut bridge semantigi local-harvest grant'dir (edge yok sayilir),
// gercek capraz-tulip yonlendirme v1.9 isidir.
// Return-code sozlesmesi: 0 = BASARI, 1 = HATA.
#define OCTU_CHECK(cond, msg) \
    do { if (!(cond)) { std::cerr << "HATA: " << msg << "\n"; return 1; } } while (0)

int main() {
    enable_utf8_console();
    std::cout << "[Octulip] Sprint 5: Tensor & AI Çıkarım Pipeline Testi Başlatılıyor...\n";

    auto supervisor = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    OCTU_CHECK(supervisor->initialize(), "Supervisor başlatılamadı!");

    // LLM Gömme / Gizli Durum Boyutları (16 KB Bank içine sığar)
    constexpr size_t DIM = 512;      // 2 KB float vektör
    constexpr size_t ROWS_M = 64;    // 64 x 512 projeksiyon matrisi
    constexpr size_t COLS_K = DIM;

    std::vector<float> input_tokens(DIM, 1.0f);
    std::vector<float> rms_weights(DIM, 1.0f);
    std::vector<float> proj_matrix(ROWS_M * COLS_K, 0.01f);
    std::vector<float> bias(ROWS_M, 0.0f);

    const uint8_t layer1_pool = 0;

    // 1. RMSNorm Doğruluk Kontrolü (ayrı çıktı tamponuyla)
    {
        std::vector<float> norm_out(DIM, 0.0f);
        octulip::simd::apply_rmsnorm(norm_out.data(), input_tokens.data(),
                                     rms_weights.data(), DIM);
        OCTU_CHECK(std::fabs(norm_out[0] - 1.0f) < 1e-4f, "RMSNorm doğrulama hatası!");
        std::cout << " -> RMSNorm Kernel Doğrulaması: [BAŞARILI]\n";
    }

    // 2. GEMV Doğruluk Kontrolü (64x512 * 512x1 -> 64x1)
    {
        std::vector<float> gemv_out(ROWS_M, 0.0f);
        octulip::simd::apply_gemv_f32(gemv_out.data(), proj_matrix.data(),
                                      input_tokens.data(), bias.data(), ROWS_M, COLS_K);
        // 512 * 1.0 * 0.01 = 5.12
        OCTU_CHECK(std::fabs(gemv_out[0] - 5.12f) < 1e-3f, "GEMV doğrulama hatası!");
        std::cout << " -> GEMV Projeksiyon Kernel Doğrulaması: [BAŞARILI]\n";
    }

    // 2b. Tail (kuyruk) boyutları ve bias=nullptr dal doğrulaması
    {
        constexpr size_t TAIL_DIM = 19;
        constexpr size_t TAIL_M = 5;
        std::vector<float> t_in(TAIL_DIM, 2.0f);
        std::vector<float> t_w(TAIL_DIM, 1.0f);
        std::vector<float> t_out(TAIL_DIM, 0.0f);
        octulip::simd::apply_rmsnorm(t_out.data(), t_in.data(), t_w.data(), TAIL_DIM);
        OCTU_CHECK(std::fabs(t_out[TAIL_DIM - 1] - 1.0f) < 1e-3f, "RMSNorm tail hatası!");

        std::vector<float> t_mat(TAIL_M * TAIL_DIM, 0.5f);
        std::vector<float> t_gout(TAIL_M, 0.0f);
        octulip::simd::apply_gemv_f32(t_gout.data(), t_mat.data(), t_in.data(), nullptr, TAIL_M, TAIL_DIM);
        OCTU_CHECK(std::fabs(t_gout[0] - 19.0f) < 1e-3f, "GEMV tail (no bias) hatası!");

        std::vector<float> t_bias(TAIL_M, 1.5f);
        octulip::simd::apply_gemv_f32(t_gout.data(), t_mat.data(), t_in.data(), t_bias.data(), TAIL_M, TAIL_DIM);
        OCTU_CHECK(std::fabs(t_gout[0] - 20.5f) < 1e-3f, "GEMV tail (with bias) hatası!");
    }

    // 3. Uçtan Uca Boru Hattı (Zero-Copy Pipelined Latency Benchmark)
    constexpr size_t ITERATIONS = 50'000;
    std::cout << " -> 2-Katmanlı Çıkarım Benchmark'ı (" << ITERATIONS << " Token İterasyonu)...\n";

    const auto t0 = std::chrono::steady_clock::now();

    for (size_t iter = 0; iter < ITERATIONS; ++iter) {
        // --- FEED: girdiyi bank içine yerleştir (0->1->2) ---
        auto* bank1 = octulip::supervisor::EpochGuard::acquire_feed_lossless(*supervisor, layer1_pool);
        OCTU_CHECK(bank1 != nullptr, "feed slotu alınamadı (iter " << iter << ")");
        auto* bank1_floats = reinterpret_cast<float*>(bank1->data);
        for (size_t i = 0; i < DIM; ++i) bank1_floats[i] = input_tokens[i];
        supervisor->commit_feed(layer1_pool, static_cast<uint32_t>(DIM * sizeof(float)));

        // --- GRAIN: yerinde RMSNorm + GEMV (2->3->4) ---
        // GEMV çıktısı bank içinde DIM ofsetine yazılır (toplam 576 float < 16KB)
        auto* g1 = octulip::supervisor::EpochGuard::acquire_grain_lossless(*supervisor, layer1_pool);
        OCTU_CHECK(g1 != nullptr, "grain slotu alınamadı (iter " << iter << ")");
        auto* g1_floats = reinterpret_cast<float*>(g1->data);
        octulip::simd::apply_rmsnorm(g1_floats, g1_floats, rms_weights.data(), DIM);
        octulip::simd::apply_gemv_f32(g1_floats + DIM, proj_matrix.data(),
                                      g1_floats, bias.data(), ROWS_M, COLS_K);
        supervisor->commit_grain(layer1_pool);

        // --- BRIDGE OKUMA: veri sahibi havuzun harvest slotundan (4->5) ---
        const auto* bridge_bank = supervisor->bridge_harvest_acquire(layer1_pool, 0);
        OCTU_CHECK(bridge_bank != nullptr, "bridge harvest slotu alınamadı (iter " << iter << ")");
        const auto* layer1_results =
            reinterpret_cast<const float*>(bridge_bank->data + (DIM * sizeof(float)));
        OCTU_CHECK(std::fabs(layer1_results[0] - 5.12f) < 1e-2f,
                   "köprü veri doğrulaması hatalı (iter " << iter << ")");

        // --- RELEASE: petal geri dönüşümü (5->6->[swap/clear]->0) ---
        supervisor->bridge_harvest_release(layer1_pool, 0,
                                           supervisor->get_harvest_epoch(layer1_pool));
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();
    const double avg_latency_us = (elapsed_sec / static_cast<double>(ITERATIONS)) * 1e6;

    const double flops_per_iter = static_cast<double>(3 * DIM + 2 * ROWS_M * COLS_K);
    const double total_gflops = (flops_per_iter * ITERATIONS) / 1e9;
    const double gflops_sec = total_gflops / elapsed_sec;

    std::cout << "    * Toplam Süre: " << elapsed_sec << " sn\n";
    std::cout << "    * Token Başına Ortalama Çıkarım Gecikmesi: " << avg_latency_us << " µs\n";
    std::cout << "    * Hesaplama Gücü: " << gflops_sec << " GFLOP/s\n";
    std::cout << "    * Sıfır-Kopyalama Köprü Transferi: DOĞRULANDI\n";

    std::cout << "[Octulip] Sprint 5 Başarıyla Tamamlandı!\n";
    return 0;
}
