#pragma once

#include <array>
#include <cstdint>
#include <cmath>
#include <algorithm>

namespace octulip::ai {

// Sıfır heap, sabit boyutlu, L1 dostu Contextual Bandit
// Eylemler:
// 0: Doğrudan L1 Ring'e yaz
// 1: SQLite WAL Kuyruğuna yönlendir (Write-heavy)
// 2: DuckDB Sütunsal Arabelleğine yönlendir (Read/Analytic-heavy)
enum class RouteAction : uint8_t {
    L1_RING = 0,
    SQLITE_WAL = 1,
    DUCKDB_COLUMNAR = 2,
    COUNT = 3
};

class alignas(64) FastContextualBandit {
public:
    static constexpr size_t NUM_FEATURES = 4; // [Erişim Sıklığı, Yazma/Okuma Oranı, Paket Boyutu, Kuyruk Derinliği]
    static constexpr size_t NUM_ACTIONS = static_cast<size_t>(RouteAction::COUNT);

private:
    // Her eylem için ağırlık vektörü (Weights)
    alignas(64) std::array<std::array<float, NUM_FEATURES>, NUM_ACTIONS> weights_{};
    float learning_rate_{0.05f};
    float exploration_factor_{0.1f};

public:
    constexpr FastContextualBandit() noexcept {
        // Başlangıçta nötr ağırlıklar
        for (auto& action_weights : weights_) {
            action_weights.fill(0.1f);
        }
    }

    // Skor hesaplama: Dot product (SIMD dostu)
    [[nodiscard]] RouteAction predict(const std::array<float, NUM_FEATURES>& context) const noexcept {
        float best_score = -1e9f;
        size_t best_action = 0;

        for (size_t a = 0; a < NUM_ACTIONS; ++a) {
            float score = 0.0f;
            for (size_t f = 0; f < NUM_FEATURES; ++f) {
                score += context[f] * weights_[a][f];
            }
            // Üst güven sınırı (Upper Confidence Bound / UCB esintisi)
            if (score > best_score) {
                best_score = score;
                best_action = a;
            }
        }
        return static_cast<RouteAction>(best_action);
    }

    // Geri besleme (Reward: Gecikme ne kadar düşükse reward o kadar yüksek)
    // Reward: [0.0 (Kötü/Tıkalı) -> 1.0 (Mükemmel/Ultra hızlı)]
    void update(RouteAction action, const std::array<float, NUM_FEATURES>& context, float reward) noexcept {
        const size_t a = static_cast<size_t>(action);
        if (a >= NUM_ACTIONS) return;

        // Hata gradyanı: (Hedef Reward - Mevcut Tahmin)
        float current_pred = 0.0f;
        for (size_t f = 0; f < NUM_FEATURES; ++f) {
            current_pred += context[f] * weights_[a][f];
        }

        float error = reward - current_pred;

        // SGD Ağırlık Güncellemesi
        for (size_t f = 0; f < NUM_FEATURES; ++f) {
            weights_[a][f] += learning_rate_ * error * context[f];
            // Taşmaları önlemek için klipleme
            weights_[a][f] = std::clamp(weights_[a][f], -5.0f, 5.0f);
        }
    }
};

} // namespace octulip::ai
