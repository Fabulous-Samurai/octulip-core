#include <gtest/gtest.h>
#include "../c_api/octulip_c_api.h"
#include <thread>
#include <atomic>
#include <chrono>

// v1.8.x FIX: "total_tasks_stolen > 0" flaky idi. Runtime o kadar hizlandi ki
// 1000 mikro-gorev (~10-20ns) hirsizlar dokunamadan worker 0 tarafindan
// bitirilebiliyordu (ilk ctest turunda stolen=0, ikinci turda >0).
// Cozum: gorev govdesi ~85us'lik spin ile agirlastirildi -> worker 0 ilk
// gorevde takilirken hirsizlar kuyruktan kesin ceker (deque ~1000 derin).

#if defined(__SANITIZE_THREAD__)
#define OCTULIP_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define OCTULIP_TEST_TSAN 1
#endif
#endif

TEST(CoreStatsTest, TelemetryAndWorkStealing) {
#if defined(OCTULIP_TEST_TSAN)
    constexpr uint32_t kNumWorkers = 4;
    constexpr int kSpinIters = 20;      // TSan 2000 iterde 10sn timeout veriyor
#else
    constexpr uint32_t kNumWorkers = 8;
    constexpr int kSpinIters = 2000;
#endif
    // 1. Lisans Doğrula
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    // 2. Engine ve Runtime Başlat
    OctulipHandle handle = octulip_create();
    ASSERT_NE(handle, nullptr);

    OctulipRuntimeConfig rt_cfg{};
    rt_cfg.num_workers    = kNumWorkers;
    rt_cfg.cpu_policy     = OCTULIP_CPU_SEQUENTIAL;
    rt_cfg.core_map       = nullptr;
#if defined(OCTULIP_TEST_TSAN)
    rt_cfg.pin_cores      = 0;
#else
    rt_cfg.pin_cores      = 1;
#endif
    rt_cfg.boost_priority = 0; // CI/IDE altinda ana thread starvation'ini onler
    rt_cfg.idle_policy    = 1; // Adaptive
    rt_cfg.inbox_capacity = 0;
    OctulipRuntimeHandle runtime = octulip_runtime_create_ex(&rt_cfg);
    ASSERT_NE(runtime, nullptr);
    octulip_runtime_start(runtime);

    // 3. 1000 Paket Gönder ve Sürekli Boşalt (Deadlock/Overflow Önlenir)
    // Not: c_api/octulip_c_api.cpp içindeki arka plan AsyncDBPump (io_pump) da
    // aynı ring_buffer üzerinden commit_next() tükettiği için pushed_count > 0
    // koşulu çift tüketici yarışında sonsuza dek kalıcı > 0 olabiliyordu.
    std::atomic<bool> pushing_done(false);

    std::thread producer([&]() {
        for (int i = 1; i <= 1000; ++i) {
            OctulipPacket pkt{};
            pkt.id = i;
            pkt.x = 1.0f * i;
            while (!octulip_push_packet(handle, &pkt)) {
                std::this_thread::yield();
            }
        }
        pushing_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&]() {
        OctulipPacket out_pkt;
        while (octulip_pop_packet(handle, &out_pkt) ||
               !pushing_done.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    });

    // 4. 1000 AĞIR Görevi Worker 0'a Yükle (hirsizlik garantisi icin)
    std::atomic<int> tasks_done(0);
    for (int i = 0; i < 1000; ++i) {
        octulip_runtime_submit(runtime, [](void* arg, uint32_t) {
            auto* counter = static_cast<std::atomic<int>*>(arg);
            volatile float sink = 1.0f;      // derleyici silmesin
            for (int k = 0; k < kSpinIters; ++k) { // ~85us @Intel pause-latency donanim
                sink *= 1.0001f;
            }
            (void)sink;
            counter->fetch_add(1, std::memory_order_release);
        }, &tasks_done, 0);
    }

    // Görevlerin bitmesini bekle (30 sn pay — agir gorevler icin)
    auto start = std::chrono::steady_clock::now();
    while (tasks_done.load(std::memory_order_acquire) < 1000) {
        std::this_thread::yield();
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now - start).count() > 30.0) {
            FAIL() << "Görevler zaman aşımına uğradı!";
            break;
        }
    }

    producer.join();
    consumer.join();

    // 5. Telemetri Verisini Çek
    OctulipCoreStats stats{};
    octulip_get_core_stats(handle, runtime, &stats);

    // 6. Doğrulamalar
    EXPECT_GE(stats.total_processed_packets, 1000);
    EXPECT_GE(stats.total_tasks_executed, 1000);
    EXPECT_GT(stats.total_tasks_stolen, 0)   // agir gorevler -> steal GARANTILI
        << "Hirsizlik gerceklesmedi — task sureleri ya cok kisa ya steal yolu bozuk!";
    EXPECT_EQ(stats.active_workers, kNumWorkers);

    // 7. Temizlik
    octulip_runtime_stop(runtime);
    octulip_runtime_destroy(runtime);
    octulip_destroy(handle);
}
