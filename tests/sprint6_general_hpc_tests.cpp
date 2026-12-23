#include "include/octulip.hpp"
#include <iostream>
#include <vector>
#include <cmath>

#if defined(_WIN32)
    #include "../core/win_compat.h"
#endif

inline void enable_utf8_console() noexcept {
#if defined(_WIN32)
    ::SetConsoleOutputCP(65001);
    ::SetConsoleCP(65001);
#endif
}

struct alignas(16) ScientificSample {
    uint64_t timestamp;
    double values[4];
};
// sizeof = 48 (alignas(16) padding dahil) — asagidaki dogrulamalar buna bagli

#define OCTU_CHECK(cond, msg) \
    do { if (!(cond)) { std::cerr << "HATA: " << msg << "\n"; return 1; } } while (0)

int main() {
    enable_utf8_console();
    std::cout << "[Octulip] Sprint 6: Genel Amaçlı HPC Engine Doğrulaması...\n";
    std::cout << "  sizeof(ScientificSample) = " << sizeof(ScientificSample) << "\n";

    octulip::Engine engine;
    OCTU_CHECK(engine.init(), "Engine başlatılamadı!");

    const uint8_t pool = 0;
    constexpr size_t SAMPLE_COUNT = 100;
    constexpr size_t SAMPLE_SZ = sizeof(ScientificSample);

    std::vector<ScientificSample> dataset(SAMPLE_COUNT);
    for (size_t i = 0; i < SAMPLE_COUNT; ++i) {
        dataset[i].timestamp = i * 10;
        dataset[i].values[0] = static_cast<double>(i) * 1.5;
        dataset[i].values[1] = static_cast<double>(i) * 2.5;
        dataset[i].values[2] = static_cast<double>(i) * 3.5;
        dataset[i].values[3] = static_cast<double>(i) * 4.5;
    }

    // ============ AKIŞ A: Feed -> Grain -> Harvest ============
    std::cout << " -> [A] Push...";
    engine.push_packet(pool, dataset.data(), dataset.size(), 0xDEADBEEF);
    std::cout << " OK (beklenen payload=" << SAMPLE_COUNT * SAMPLE_SZ << ")\n";

    // Grain aşamasında durum tespiti (payload_bytes + petal kimliği)
    size_t grain_bytes = 0;
    const void* grain_ptr = nullptr;
    bool grain_tag_ok = false;
    engine.process_in_place(pool, [&](octulip::core::BankPayload& bank) {
        grain_bytes = bank.header.payload_bytes;
        grain_ptr   = &bank;
        grain_tag_ok = (bank.header.tag == 0xDEADBEEF);
        const size_t count = grain_bytes / SAMPLE_SZ;
        auto* samples = reinterpret_cast<ScientificSample*>(bank.data);
        for (size_t i = 0; i < count; ++i) {
            samples[i].values[0] *= 2.0;
            samples[i].values[1] *= 2.0;
        }
        std::cout << "  [grain] ptr=" << grain_ptr
                  << " payload_bytes=" << grain_bytes
                  << " count=" << count
                  << " tag_ok=" << grain_tag_ok << "\n";
    });
    OCTU_CHECK(grain_tag_ok, "Bank etiketi korunmadi!");
    OCTU_CHECK(grain_bytes == SAMPLE_COUNT * SAMPLE_SZ,
               "grain payload_bytes beklenmedik: " << grain_bytes);

    // Harvest aşaması — lambda icinden main'e veri tası (lambda-return tuzağı yok)
    size_t harvest_bytes = 0;
    const void* harvest_ptr = nullptr;
    bool harvest_tag_ok = false;
    bool harvest_values_ok = true;
    engine.harvest_packet(pool, [&](const octulip::core::BankPayload& bank) {
        harvest_bytes = bank.header.payload_bytes;
        harvest_ptr   = &bank;
        harvest_tag_ok = (bank.header.tag == 0xDEADBEEF);
        const size_t count = harvest_bytes / SAMPLE_SZ;
        const auto* samples = reinterpret_cast<const ScientificSample*>(bank.data);
        std::cout << "  [harvest] ptr=" << harvest_ptr
                  << " payload_bytes=" << harvest_bytes
                  << " count=" << count
                  << " tag_ok=" << harvest_tag_ok << "\n";
        if (harvest_ptr != grain_ptr) {
            std::cout << "  !!! UYARI: grain ve harvest FARKLI petal!\n";
        }
        for (size_t i = 0; i < count && i < SAMPLE_COUNT; ++i) {
            if (std::fabs(samples[i].values[0] - (i * 1.5 * 2.0)) > 1e-9 ||
                std::fabs(samples[i].values[1] - (i * 2.5 * 2.0)) > 1e-9) {
                harvest_values_ok = false;
            }
        }
        if (count != SAMPLE_COUNT) harvest_values_ok = false;
    });

    OCTU_CHECK(harvest_tag_ok, "Hasatta etiket kayboldu!");
    OCTU_CHECK(harvest_ptr == grain_ptr, "Harvest farkli petal dondu (state makinesi sapiti)!");
    OCTU_CHECK(harvest_bytes == SAMPLE_COUNT * SAMPLE_SZ,
               "harvest payload_bytes beklenmedik: " << harvest_bytes
               << " (beklenen " << SAMPLE_COUNT * SAMPLE_SZ << ")");
    OCTU_CHECK(harvest_values_ok, "Hasat değer doğrulaması hatalı!");
    std::cout << " -> [A] Feed-Grain-Harvest dogrulandi.\n";

    // ============ AKIŞ B: Köprü okuma (veri sahibi havuz) ============
    std::cout << " -> [B] İkinci paket...";
    engine.push_packet(pool, dataset.data(), dataset.size(), 0xCAFEBABE);
    std::cout << " OK\n";

    engine.process_in_place(pool, [](octulip::core::BankPayload& bank) {
        auto* samples = reinterpret_cast<ScientificSample*>(bank.data);
        const size_t count = bank.header.payload_bytes / sizeof(ScientificSample);
        for (size_t i = 0; i < count; ++i) samples[i].values[0] *= 2.0;
    });

    auto view = engine.acquire_neighbor_view(pool, 0);
    OCTU_CHECK(!view.empty(), "Köprü boş döndü!");
    OCTU_CHECK(view.size() >= SAMPLE_COUNT * SAMPLE_SZ,
               "Köprü span yetersiz: " << view.size());
    const auto* bs = reinterpret_cast<const ScientificSample*>(view.data());
    for (size_t i = 0; i < SAMPLE_COUNT; ++i) {
        OCTU_CHECK(std::fabs(bs[i].values[0] - (i * 1.5 * 2.0)) < 1e-9,
                   "Köprü veri hatası (örnek " << i << ")");
    }
    engine.release_neighbor_view(pool, 0, 0);
    std::cout << " -> [B] Sifir-kopyalama köprü okumasi dogrulandi.\n";

    std::cout << "[Octulip] Sprint 6 Tamamlandi!\n";
    return 0;
}
