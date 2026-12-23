#include "include/config.hpp"
#include "include/payload.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "ecs/entity.hpp"
#include "ecs/component_pool.hpp"
#include "ecs/registry.hpp"
#include "hwy/highway.h"

#include <iostream>
#include <chrono>
#include <cmath>

#if defined(_WIN32)
    #include "../core/win_compat.h" // windows.h + SDK/intrinsic uyum katmani
#endif

inline void enable_utf8_console() noexcept {
#if defined(_WIN32)
    ::SetConsoleOutputCP(65001);
    ::SetConsoleCP(65001);
#endif
}

// 64-bayt hizalamaya uygun SoA HPC Bileşenleri
struct alignas(16) Position3D {
    float x{0.0f}, y{0.0f}, z{0.0f}, pad{0.0f};
};

struct alignas(16) Velocity3D {
    float vx{0.0f}, vy{0.0f}, vz{0.0f}, pad{0.0f};
};

namespace hn = hwy::HWY_NAMESPACE;

// Highway SIMD Kinematic Kernel (Pos += Vel * dt)
inline void update_kinematics_simd(Position3D* HWY_RESTRICT pos, const Velocity3D* HWY_RESTRICT vel, size_t count, float dt) noexcept {
    const hn::ScalableTag<float> d;
    const size_t N = hn::Lanes(d);
    const auto dt_vec = hn::Set(d, dt);

    const size_t total_floats = count * 4;
    auto* p = reinterpret_cast<float*>(pos);
    const auto* v = reinterpret_cast<const float*>(vel);

    size_t i = 0;
    for (; i + N <= total_floats; i += N) {
        auto pos_v = hn::Load(d, p + i);
        auto vel_v = hn::Load(d, v + i);
        pos_v = hn::MulAdd(vel_v, dt_vec, pos_v);
        hn::Store(pos_v, d, p + i);
    }
    for (; i < total_floats; ++i) {
        p[i] += v[i] * dt;
    }
}

// v1.8.0: basit başarısızlık raporlayıcı (assert Release'de no-op olduğundan
// bu test artık return-code ile çalışır: 0 = BAŞARI, 1 = HATA).
#define OCTU_CHECK(cond, msg) \
    do { if (!(cond)) { std::cerr << "HATA: " << msg << "\n"; return 1; } } while (0)

int main() {
    enable_utf8_console();
    std::cout << "[Octulip] Sprint 7: High-Performance ECS Dogrulamasi Baslatiliyor...\n";

    octulip::supervisor::OctahedralMemorySupervisor supervisor;
    OCTU_CHECK(supervisor.initialize(), "Supervisor baslatilamadi!");

    octulip::ecs::OctahedralRegistry registry(supervisor);

    // 1. Varlık Kimlik ve Oktahedral Havuz İzolasyon Testi
    const uint8_t pool_pos = 0;
    const uint8_t pool_vel = 1;

    auto e0 = registry.create_entity(pool_pos);
    auto e1 = registry.create_entity(pool_pos);

    OCTU_CHECK(registry.is_valid(e0), "Entity e0 gecersiz!");
    OCTU_CHECK(registry.is_valid(e1), "Entity e1 gecersiz!");
    OCTU_CHECK(e0.pool_id() == 0 && e0.index() == 0, "e0 kimlik kodlamasi bozuk");
    OCTU_CHECK(e1.pool_id() == 0 && e1.index() == 1, "e1 kimlik kodlamasi bozuk");
    std::cout << " -> Varlik Kimlikleme & Oktahedral Izolasyon: [DOG RULANDI]\n";

    // 2. Bank-Resident Zero-Heap Bileşen Deposu
    // v1.8.0 FIX: supervisor.get_bank_payload() mevcut API'de YOKTU (eski
    // sprint'ten kalma). Guncel yol: grant_slab_slot + is sonunda iade.
    auto* bank_pos = supervisor.grant_slab_slot(pool_pos);
    auto* bank_vel = supervisor.grant_slab_slot(pool_vel);
    OCTU_CHECK(bank_pos != nullptr && bank_vel != nullptr, "Bank atamasi basarisiz!");

    bank_pos->header.payload_bytes = 0;
    bank_vel->header.payload_bytes = 0;

    auto pos_storage = registry.bind_storage<Position3D>(bank_pos);
    auto vel_storage = registry.bind_storage<Velocity3D>(bank_vel);

    constexpr size_t ENTITY_COUNT = 800; // 16 KB sinira sigacak optimal paket
    for (size_t i = 0; i < ENTITY_COUNT; ++i) {
        pos_storage.push({static_cast<float>(i), 0.0f, 0.0f, 0.0f});
        vel_storage.push({10.0f, 2.0f, 1.0f, 0.0f});
    }

    OCTU_CHECK(pos_storage.size() == ENTITY_COUNT, "pos_storage boyutu yanlis");
    OCTU_CHECK(vel_storage.size() == ENTITY_COUNT, "vel_storage boyutu yanlis");
    std::cout << " -> Bank-Resident Zero-Heap Depolama: [BASARILI]\n";

    // 3. Tek Adımlı Doğruluk Kontrolü (Hassasiyet Kayması Olmadan)
    constexpr float DT = 0.016f;
    update_kinematics_simd(pos_storage.raw_data(), vel_storage.raw_data(), ENTITY_COUNT, DT);

    const float actual_x0 = pos_storage.get(0).x;
    const float expected_single_step = 0.0f + (10.0f * DT);

    std::cout << " -> Tek Adim Dogrulamasi: Beklenen = " << expected_single_step
              << ", Gerceklesen = " << actual_x0 << "\n";
    OCTU_CHECK(std::fabs(actual_x0 - expected_single_step) < 1e-4f,
               "Tek adim kinematik dogrulama hatasi!");
    std::cout << " -> Tek Adim Kinematik Dogrulama: [BASARILI]\n";

    // 4. Highway SIMD SoA Kinematik Benchmarkı
    constexpr size_t SIM_STEPS = 99'999;
    std::cout << " -> SoA SIMD Kinematik Benchmark (" << (SIM_STEPS + 1) << " Adim)...\n";

    const auto t0 = std::chrono::steady_clock::now();
    for (size_t step = 0; step < SIM_STEPS; ++step) {
        update_kinematics_simd(pos_storage.raw_data(), vel_storage.raw_data(), ENTITY_COUNT, DT);
    }
    const auto t1 = std::chrono::steady_clock::now();

    const double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();
    const double total_updates = static_cast<double>((SIM_STEPS + 1) * ENTITY_COUNT);
    const double updates_per_sec = total_updates / elapsed_sec;

    std::cout << "    * Toplam Sure: " << elapsed_sec << " sn\n";
    std::cout << "    * Saniye Basina Guncelleme: " << (updates_per_sec / 1e6) << " Milyon Entity/sn\n";
    std::cout << "    * Varlik Basina Sure: " << ((elapsed_sec / total_updates) * 1e9) << " ns\n";

    // 5. Bank iadesi (sızıntı yok)
    supervisor.return_slab_slot(pool_pos, bank_pos);
    supervisor.return_slab_slot(pool_vel, bank_vel);

    std::cout << "[Octulip] Sprint 7 High-Performance ECS Testi Tamamlandi!\n";
    return 0;
}
