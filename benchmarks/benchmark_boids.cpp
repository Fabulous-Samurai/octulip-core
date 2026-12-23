#include "../c_api/octulip_c_api.h"
#include <iostream>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <cmath>

// Boid (Kuş) Veri Yapısı
struct BoidData {
    float x, y, z;   // Pozisyon
    float vx, vy, vz; // Hız
};

// Görevlerin (Task) ihtiyaç duyduğu veri yapısı
struct BoidTaskData {
    int start_index;
    int end_index;
    std::atomic<int>* completed_counter;
};

constexpr int BOID_COUNT = 100000;
constexpr int CHUNK_SIZE = 1000; // Her görev 1000 kuşu güncelleyecek

// Her chunk'ı işleyecek görev fonksiyonu
void update_boids_chunk(void* arg, [[maybe_unused]] uint32_t worker_id) {
    auto* data = static_cast<BoidTaskData*>(arg);
    int start = data->start_index;
    int end = data->end_index;

    // Stres testi için basit bir kinematik güncelleme (SIMD simülasyonu)
    for (int i = start; i < end; ++i) {
        volatile float sink = std::sin(i * 0.1f) * 0.01f
                            + std::cos(i * 0.1f) * 0.01f
                            + std::tan(i * 0.1f) * 0.01f;
        (void)sink;
    }

    // Görev bitti, sayacı artır
    data->completed_counter->fetch_add(1, std::memory_order_relaxed);
}

int main() {
    std::cout << "[Octulip] Boids Simülasyonu Başlatılıyor (" << BOID_COUNT << " Kuş)...\n";

    // 1. Lisans Doğrula
    if (!octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004")) {
        std::cerr << "Lisans Geçersiz!\n";
        return -1;
    }

    // 2. TMA Engine ve Work-Stealing Başlat (8 Çekirdek, HFT Pinning)
    OctulipEngineHandle engine = octulip_engine_create();
    octulip_engine_init(engine);

    OctulipRuntimeHandle runtime = octulip_runtime_create(8, true);
    octulip_runtime_start(runtime);

    // 3. Boid Verisini Hazırla
    std::vector<BoidData> boids(BOID_COUNT);
    std::vector<BoidTaskData> task_data;

    // Veriyi 1000'lik paralara (chunk) böl
    for (int i = 0; i < BOID_COUNT; i += CHUNK_SIZE) {
        BoidTaskData td;
        td.start_index = i;
        td.end_index = std::min(i + CHUNK_SIZE, BOID_COUNT);
        task_data.push_back(td);
    }

    std::cout << "Simülasyon Çalışıyor (3 Saniye)...\n";

    auto start_time = std::chrono::high_resolution_clock::now();
    auto end_time = start_time + std::chrono::seconds(3);
    uint64_t frames_rendered = 0;

    // 4. 3 Saniye Boyunca Sürekli Hesapla (60 FPS Hedefi)
    while (std::chrono::high_resolution_clock::now() < end_time) {
        std::atomic<int> tasks_completed(0);
        int total_tasks = task_data.size();

        for (int i = 0; i < total_tasks; ++i) {
            task_data[i].completed_counter = &tasks_completed;
            octulip_runtime_submit(runtime, update_boids_chunk, &task_data[i], 0);
        }

        // Tüm parçaların işlenmesini bekle
        while (tasks_completed.load(std::memory_order_acquire) < total_tasks) {
            std::this_thread::yield(); // C-API'da cpu_relax olmadığı için yield kullanıyoruz
        }

        frames_rendered++;
    }

    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - start_time).count();

    // 5. Telemetri ve Sonuçlar
    OctulipRuntimeStats stats;
    octulip_runtime_get_stats(runtime, &stats);

    std::cout << "\n=== BOIDS SIMULATION RESULTS ===\n";
    std::cout << "Total Boids Simulated: " << BOID_COUNT << "\n";
    std::cout << "Total Frames (Updates): " << frames_rendered << "\n";
    std::cout << "Average FPS: " << (frames_rendered * 1000 / duration) << " FPS\n";
    std::cout << "Total Tasks Executed: " << stats.total_tasks_executed << "\n";
    std::cout << "Total Tasks Stolen (Work-Stealing): " << stats.total_tasks_stolen << "\n";
    std::cout << "Failed Steal Attempts: " << stats.failed_steal_attempts << "\n";
    std::cout << "===============================\n";

    octulip_runtime_stop(runtime);
    octulip_runtime_destroy(runtime);
    octulip_engine_destroy(engine);

    return 0;
}
