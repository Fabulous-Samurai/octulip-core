// ============================================================================
// examples/quickstart.cpp — Octulip SDK Quickstart (v1.9.1)
//
// Akış: UTF-8 konsol -> Lisans + tier sorgusu -> AUTO core map ->
// TMA Engine -> Work-Stealing Runtime -> 100.000 görev -> wait_idle -> temizlik.
//
// v1.9.1: octulip_get_license_tier() (keygen -> DLL -> C-API zincir kanıtı),
// UTF-8 konsol desteği (Windows'ta SetConsoleOutputCP(CP_UTF8) — Türkçe
// karakterler mojibake olmadan yazılır).
//
// ÖNEMLİ: Bu dosyanın UTF-8 (BOM'suz) olarak kaydedilmesi gerekir.
// VS Code: sağ alt köşe kodlamayı gösterir; "UTF-8" görünmeli.
// PowerShell çıktı için: [Console]::OutputEncoding = [Text.Encoding]::UTF8
// veya chcp 65001 ile başlatın.
// ============================================================================

#include <iostream>
#include <cstdlib>
#include <thread>
#include <atomic>
#include "c_api/octulip_c_api.h"

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#endif

// Windows konsolunu UTF-8'e geçir — Türkçe karakterler düzgün yazılsın.
// (win_compat.h zaten global include ediliyor; burada sadece CP ayarı var,
//  intrinsic çakışması riski yok.)
static void enable_utf8_console() noexcept {
#if defined(_WIN32)
    ::SetConsoleOutputCP(65001); // CP_UTF8
    ::SetConsoleCP(65001);
#endif
}

// Lisans anahtari ortam degiskeninden okunur; repoya gomulu anahtar tutulmaz.
// Ornek: set OCTULIP_LICENSE_KEY=OCTU-IND-... (Windows) / export ... (Linux)
static const char* read_license_key() {
    const char* key = std::getenv("OCTULIP_LICENSE_KEY");
    return key ? key : "";
}

// C-ABI üzerinden çağrılacak basit bir görev fonksiyonu
void heavy_compute_task(void* arg, uint32_t worker_id) {
    auto* counter = static_cast<std::atomic<int>*>(arg);
    (void)worker_id;

    // Sahte bir hesaplama (SIMD matematik motoruna bağlanabilir)
    volatile float dummy = 1.0f;
    for (int i = 0; i < 10000; ++i) {
        dummy *= 1.0001f;
    }
    (void)dummy;

    counter->fetch_add(1, std::memory_order_relaxed);
}

int main() {
    enable_utf8_console();

    std::cout << "=== Octulip SDK v1.9.1 Quickstart ===" << std::endl;

    // 0. Lisans Doğrula (anahtar OCTULIP_LICENSE_KEY ortam değişkeninden gelir)
    const char* license_key = read_license_key();
    if (!octulip_verify_license(license_key)) {
        std::cerr << "HATA: Geçersiz veya eksik Lisans Anahtarı! "
                     "OCTULIP_LICENSE_KEY ortam değişkenini ayarlayın." << std::endl;
        return -1;
    }
    std::cout << "[+] Lisans Doğrulandı." << std::endl;

    // --- v1.9.1: Katman sorgusu (keygen -> DLL -> C-API zincir kanıtı) ------
    const int32_t tier = octulip_get_license_tier();
    const char* tier_name = (tier == 1) ? "Indie"
                          : (tier == 2) ? "Jam"
                          : (tier == 3) ? "Team"
                          : "None";
    std::cout << "[+] Lisans Katmanı: " << tier << " (" << tier_name << ")" << std::endl;

    // --- v1.9.0: AUTO core map doğrulaması (topoloji taraması) --------------
    // Ölçüldü (255U): "2 3 4 5 6 7 8 9" -> 8 E-core seçilir, P-core'lar
    // {0,1} ve {10,11} + LP-E {12,13} main thread'e kalır. SMT kardeşler
    // (1 ve 11) atlanır.
    {
        OctulipRuntimeConfig cfg{};
        cfg.num_workers    = 8;
        cfg.cpu_policy     = OCTULIP_CPU_AUTO;
        cfg.pin_cores      = 1;
        cfg.boost_priority = 1;
        cfg.idle_policy    = 1; // Adaptive

        OctulipRuntimeHandle auto_rt = octulip_runtime_create_ex(&cfg);
        if (auto_rt) {
            uint32_t map[64];
            const uint32_t n = octulip_runtime_get_core_map(auto_rt, map, 64);
            std::cout << "[+] AUTO core map (" << n << " worker): ";
            for (uint32_t i = 0; i < n; ++i) std::cout << map[i] << ' ';
            std::cout << std::endl;
            octulip_runtime_destroy(auto_rt);
        } else {
            std::cout << "[!] AUTO runtime oluşturulamadı (skip)" << std::endl;
        }
    }

    // 1. TMA Engine Başlat
    OctulipEngineHandle engine = octulip_engine_create();
    if (!engine || !octulip_engine_init(engine)) {
        std::cerr << "Motor başlatılamadı!" << std::endl;
        return -1;
    }
    std::cout << "[+] Tulip Memory Architecture (TMA) Motoru başlatıldı." << std::endl;

    // 2. Work-Stealing Runtime Başlat (8 Çekirdek)
    OctulipRuntimeHandle runtime = octulip_runtime_create(8, true);
    if (!runtime) {
        std::cerr << "Runtime oluşturulamadı!" << std::endl;
        octulip_engine_destroy(engine);
        return -1;
    }
    octulip_runtime_start(runtime);
    std::cout << "[+] Work-Stealing Runtime (8 İşçi) başlatıldı." << std::endl;

    // 3. 100.000 Görevi Worker 0'a Yığ (Diğerleri Çalacak — steal yolu)
    constexpr int TOTAL_TASKS = 100000;
    std::atomic<int> completed_tasks(0);

    std::cout << "[>] 100.000 görev gönderiliyor..." << std::endl;
    for (int i = 0; i < TOTAL_TASKS; ++i) {
        octulip_runtime_submit(runtime, heavy_compute_task, &completed_tasks, 0);
    }

    // 4. Bitmesini Bekle
    while (completed_tasks.load() < TOTAL_TASKS) {
        std::this_thread::yield();
    }
    std::cout << "[+] Tüm görevler 8 çekirdek tarafından paralel olarak tamamlandı!" << std::endl;

    // 5. Temizlik (v1.9.0: wait_idle -> stop -> destroy sırası)
    octulip_runtime_wait_idle(runtime, 2'000'000'000ull); // 2s üst sınır
    octulip_runtime_stop(runtime);
    octulip_runtime_destroy(runtime);
    octulip_engine_destroy(engine);

    std::cout << "=== Test Başarılı ===" << std::endl;
    return 0;
}
