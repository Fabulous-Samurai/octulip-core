#include "../include/config.hpp"
#include "../include/payload.hpp"
#include "../simd/vector_ops.hpp"
#include <iostream>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdint>

#if defined(_WIN32)
    #include "../core/win_compat.h"
#endif

inline void enable_utf8_console() noexcept {
#if defined(_WIN32)
    ::SetConsoleOutputCP(65001);
    ::SetConsoleCP(65001);
#endif
}

// v1.8.x FIX: PinnedMemoryArena bagimliligi kaldirildi (segfault kaynagi —
// arena tahsisi assert no-op ile kontrolsuzdu). 384KB'lik alignas statik
// tampon ayni amaci gorur ve sifir bagimlilikla calisir.
// Return-code sozlesmesi: 0 = BASARI, 1 = HATA.
#define OCTU_CHECK(cond, msg) \
    do { if (!(cond)) { std::cerr << "HATA: " << msg << "\n"; return 1; } } while (0)

int main() {
    enable_utf8_console();

    std::cout << "[Octulip] Sprint 4 Google Highway SIMD Testi Başlatılıyor...\n";

    // 1. Hizalanmış Bank Tamponu
    alignas(64) static uint8_t g_bank_buffer[octulip::core::TOTAL_POOL_BYTES];
    std::memset(g_bank_buffer, 0, sizeof(g_bank_buffer));
    auto* bank = reinterpret_cast<octulip::core::BankPayload*>(g_bank_buffer);

    // 2. XOR Maskeleme Doğruluk Testi
    std::cout << " -> SIMD XOR Maskeleme Doğrulaması...";
    for (size_t i = 0; i < octulip::core::BankPayload::USABLE_DATA_SIZE; ++i) {
        bank->data[i] = static_cast<uint8_t>(i & 0xFF);
    }

    const uint8_t test_mask = 0x5A;
    octulip::simd::apply_xor_mask(bank, test_mask);

    for (size_t i = 0; i < octulip::core::BankPayload::USABLE_DATA_SIZE; ++i) {
        const uint8_t expected = static_cast<uint8_t>((i & 0xFF) ^ test_mask);
        OCTU_CHECK(bank->data[i] == expected,
                   "SIMD XOR sonucu hatali (indeks " << i << ")");
    }
    std::cout << " [DOĞRULANDI]\n";

    // 3. Float32 FMA ((v * 2.0f) + 1.5f) Doğruluk Testi
    std::cout << " -> SIMD Float32 FMA Doğrulaması...";
    constexpr size_t float_count = octulip::core::BankPayload::USABLE_DATA_SIZE / sizeof(float);
    auto* float_ptr = reinterpret_cast<float*>(bank->data);

    for (size_t i = 0; i < float_count; ++i) {
        float_ptr[i] = static_cast<float>(i) * 0.1f;
    }

    const float scale = 2.0f;
    const float bias = 1.5f;
    octulip::simd::apply_fma_f32(bank, scale, bias);

    for (size_t i = 0; i < float_count; ++i) {
        const float expected = (static_cast<float>(i) * 0.1f * scale) + bias;
        OCTU_CHECK(std::fabs(float_ptr[i] - expected) < 1e-4f,
                   "SIMD FMA sonucu hatali (indeks " << i << ")");
    }
    std::cout << " [DOĞRULANDI]\n";

    // 4. Bant Genişliği ve Throughput Performans Benchmark'ı
    std::cout << " -> SIMD Throughput Benchmark (100.000 İterasyon)... ";
    constexpr size_t iterations = 100'000;
    const auto t0 = std::chrono::steady_clock::now();

    for (size_t iter = 0; iter < iterations; ++iter) {
        octulip::simd::apply_fma_f32(bank, 1.0001f, 0.0001f);
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();
    const double total_bytes = static_cast<double>(iterations) * octulip::core::BankPayload::USABLE_DATA_SIZE;
    const double throughput_gb_s = (total_bytes / (1024.0 * 1024.0 * 1024.0)) / elapsed_sec;

    std::cout << "\n    * Süre: " << elapsed_sec << " saniye\n";
    std::cout << "    * Bant Genişliği: " << throughput_gb_s << " GB/sn (L1/L2 Önbellek Hızı)\n";

    std::cout << "[Octulip] Sprint 4 SIMD Testi Başarıyla Tamamlandı!\n";
    return 0;
}
