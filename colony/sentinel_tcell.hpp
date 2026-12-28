#pragma once

#include "include/config.hpp"
#include <atomic>
#include <array>
#include <cstdint>

namespace octulip::colony {

// TLA+ State Machine Durumları
enum class SphereState : uint8_t {
    Orbiting = 0,
    Isolated = 1
};

enum class TCellState : uint8_t {
    Patrolling = 0,
    Scanning = 1,
    Defending = 2
};

enum class CenterHealth : uint8_t {
    Clean = 0,
    Poisoned = 1
};

// T-Akyuvar (Sentinel) Sınıfı
// Bir hesaplama küresine (Sphere) eşlik eder ve güvenliği sağlar.
template <size_t NumCenters>
class alignas(64) SentinelTCell {
private:
    alignas(64) std::atomic<SphereState> sphere_state_{SphereState::Orbiting};
    alignas(64) std::atomic<TCellState> tcell_state_{TCellState::Patrolling};
    alignas(64) std::atomic<bool> tentacles_connected_{false}; // TLA+ tcellConnections

    // Lale merkezlerinin sağlık durumu
    alignas(64) std::array<std::atomic<CenterHealth>, NumCenters> center_health_{};

public:
    SentinelTCell() noexcept {
        for (auto& c : center_health_) {
            c.store(CenterHealth::Clean, std::memory_order_relaxed);
        }
    }

    // Dışarıdan zehirli paket/saldırı geldiğinde merkezi zehirler (Test simülasyonu için)
    void poison_center(size_t center_idx) noexcept {
        if (center_idx >= NumCenters) return;
        center_health_[center_idx].store(CenterHealth::Poisoned, std::memory_order_relaxed);
    }

    // 1. YÖRÜNGESEL UZANTI (ExtendTentacles)
    // T-Akyuvar tüm merkezlere aynı anda uzanır ve tarama moduna geçer.
    // Sadece küre yörüngedeyken (Orbiting) yapılabilir.
    bool extend_tentacles() noexcept {
        SphereState s_expected = SphereState::Orbiting;
        TCellState t_expected = TCellState::Patrolling;

        if (sphere_state_.load(std::memory_order_acquire) == s_expected &&
            tcell_state_.compare_exchange_strong(t_expected, TCellState::Scanning)) {
            tentacles_connected_.store(true, std::memory_order_release);
            return true;
        }
        return false;
    }

    // 2. KUANTUM TARAMA (ScanCenters)
    // Tüm merkezlere bakar. Zehir bulursa Defending moduna, hepsi temizse Patrolling moduna döner.
    void scan_centers() noexcept {
        if (tcell_state_.load(std::memory_order_acquire) != TCellState::Scanning ||
            !tentacles_connected_.load(std::memory_order_acquire)) {
            return; // TLA+ StrictScanning kuralı: Bağlantı yoksa tarama yapılamaz
        }

        bool poisoned_found = false;
        for (size_t i = 0; i < NumCenters; ++i) {
            if (center_health_[i].load(std::memory_order_acquire) == CenterHealth::Poisoned) {
                poisoned_found = true;
                break; // Bir tane zehirli bulsa yeter
            }
        }

        if (poisoned_found) {
            tcell_state_.store(TCellState::Defending, std::memory_order_release);
        } else {
            tcell_state_.store(TCellState::Patrolling, std::memory_order_release);
        }
        tentacles_connected_.store(false, std::memory_order_release); // Geri çekilir
    }

    // 3. GÜVENLİK İZOLASYONU (DefendSphere)
    // Zehirli merkez bulundu, küre anında yörüngeden çekilir (İzole edilir).
    void defend_sphere() noexcept {
        if (tcell_state_.load(std::memory_order_acquire) != TCellState::Defending) {
            return;
        }
        sphere_state_.store(SphereState::Isolated, std::memory_order_release);
        tcell_state_.store(TCellState::Patrolling, std::memory_order_release);
    }

    // 4. HÜCRESEL DİRİLME (Mitosis)
    // Küre temizlenip tekrar yörüngeye alınır.
    void mitosis() noexcept {
        SphereState expected = SphereState::Isolated;
        if (sphere_state_.compare_exchange_strong(expected, SphereState::Orbiting)) {
            for (auto& c : center_health_) {
                c.store(CenterHealth::Clean, std::memory_order_release);
            }
        }
    }

    // Durum sorgulamaları (Test ve Telemetri için)
    [[nodiscard]] SphereState get_sphere_state() const noexcept { return sphere_state_.load(std::memory_order_acquire); }
    [[nodiscard]] TCellState get_tcell_state() const noexcept { return tcell_state_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_tentacles_connected() const noexcept { return tentacles_connected_.load(std::memory_order_acquire); }
};

} // namespace octulip::colony
