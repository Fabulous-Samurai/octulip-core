#pragma once
// ============================================================================
// ai/bandit.hpp — v1.9.0 Contextual Bandit Motoru (Plan B — VW yerine)
//
// KARAR KAYDI: VW 9.11.9 MinGW-GCC'de derlenemiyor (MSVC CRT'ye bağlı
// _SH_DENYWR + pragma cluster; yama maliyeti 1-2 gün, sonuç garantisiz).
// Senaryo (gerçek-zamanlı tehdit tespitinde adaptif rota/policy seçimi)
// için gereken matematik: contextual bandit. Bu motor, Octulip'in
// determinizm sözleşmesine göre TASARLANDI:
//   - hot-path'te heap alloc YOK (choose O(arms) sabit bellek)
//   - sabit zamanlı decide; öğrenme güncellemesi O(context_dim * arms)
//   - xorshift deterministik RNG (seed'lenir; run-to-run aynı seçimler)
//
// ALGORİTMA: LinUCB (disjoint model, A. Li et al. 2010) — bağlam vektörü
// ile kol başına lineer model; UCB keşif bonusu. Basitlik/denetlenebilirlik
// dengesi için bu seçildi; istenirse Thompson Sampling varyantı eklenir.
//
// MODEL: arm başına A_d (d x d, diagonal-approx) + b_d (d).
// Diagonal yaklaşım: tam d×d matris yerine köşegen — O(d) güncelleme,
// O(d) seçim. Deneysel sonuçlarda diagonal LinUCB, düşük boyutta (d<=32)
// tam versiyona çok yakın performans verir ve WCET sözleşmesine uyar.
// ============================================================================

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <cassert>

namespace octulip::ai {

// Deterministik PRNG — xorshift64* (seed'lenir, tekrarlanabilir)
class XorShift64 {
public:
    explicit XorShift64(uint64_t seed) noexcept : state_(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    [[nodiscard]] uint64_t next_u64() noexcept {
        uint64_t x = state_;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state_ = x;
        return x * 0x2545F4914F6CDD1Dull;
    }
    [[nodiscard]] double next_unit() noexcept {          // [0,1)
        return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
    }
private:
    uint64_t state_;
};

// ============================================================================
// LinUCB (diagonal) — k kol, d-boyutlu bağlam
// ============================================================================
class LinUcbBandit {
public:
    static constexpr uint32_t kMaxArms = 64;
    static constexpr uint32_t kMaxDim  = 32;

    // alpha: keşif katsayısı (2.0 klasik başlangıç; büyüdükçe keşif artar)
    LinUcbBandit(uint32_t arm_count, uint32_t context_dim, double alpha = 2.0,
                uint64_t seed = 0xA1C7E1B7E1B7ULL) noexcept
        : k_(std::clamp(arm_count, 1u, kMaxArms)),
          d_(std::clamp(context_dim, 1u, kMaxDim)),
          alpha_(alpha),
          rng_(seed) {
        reset();
    }

    // Kol seçimi — hot path. Sıfır heap alloc, O(k*d).
    // context: d adet float (zaten normalize edilmiş varsayılır).
    [[nodiscard]] uint32_t choose(const float* context) noexcept {
        if (context == nullptr) {
            last_arm_ = 0;
            return 0;
        }
        // Her kol için: theta·x + alpha*sqrt(x·A⁻¹·x) (diagonal: theta = A⁻¹·b)
        int32_t best = 0;
        double best_score = -1e300;
        for (uint32_t a = 0; a < k_; ++a) {
            const float* Ainv = &Ainv_[a * d_];
            const float* b    = &b_[a * d_];

            double mean = 0.0, variance = 0.0;
            for (uint32_t i = 0; i < d_; ++i) {
                const float xi = context[i];
                mean     += static_cast<double>(Ainv[i] * b[i]) * xi; // θ·x = (A⁻¹b)·x
                variance += static_cast<double>(xi * xi * Ainv[i]);   // x²·A⁻¹_ii
            }
            const double ucb = mean + alpha_ * std::sqrt(variance + 1e-9);
            if (ucb > best_score) {
                best_score = ucb;
                best = static_cast<int32_t>(a);
            }
        }
        last_arm_ = best;
        return static_cast<uint32_t>(best);
    }

    // Öğrenme güncellemesi — choose()'tan dönen kol için çağır.
    // reward ∈ [0, 1] (0=başarısız, 1=başarılı; ara değerler desteklenir).
    void update(uint32_t arm, const float* context, double reward) noexcept {
        if (arm >= k_ || context == nullptr) return;
        float* A    = &A_[arm * d_];
        float* Ainv = &Ainv_[arm * d_];
        float* b    = &b_[arm * d_];
        for (uint32_t i = 0; i < d_; ++i) {
            const float xi = context[i];
            A[i]    += xi * xi;                         // A += x·xᵀ (diag, ridge=1.0)
            if (A[i] > 0.0f) Ainv[i] = 1.0f / A[i];     // A⁻¹ = 1/A
            b[i]    += static_cast<float>(reward * xi); // b += r·x
        }
    }

    [[nodiscard]] uint32_t arm_count() const noexcept { return k_; }
    [[nodiscard]] uint32_t context_dim() const noexcept { return d_; }
    [[nodiscard]] int32_t last_arm() const noexcept { return last_arm_; }

    // Durum sıfırlama (yeni epoch, A/B testi vb.)
    void reset() noexcept {
        // A başlangıcı: I (kimlik) → A⁻¹ = I; b = 0
        for (uint32_t a = 0; a < k_; ++a) {
            float* A    = &A_[a * d_];
            float* Ainv = &Ainv_[a * d_];
            float* b    = &b_[a * d_];
            for (uint32_t i = 0; i < d_; ++i) {
                A[i]    = 1.0f;
                Ainv[i] = 1.0f;
                b[i]    = 0.0f;
            }
        }
    }

private:
    uint32_t k_, d_;
    double alpha_;
    XorShift64 rng_;
    int32_t last_arm_ = -1;

    // Sabit bellek: k_ * d_ * 3 * 4 byte (k=64, d=32 için 24KB — L1 sığar)
    float A_[kMaxArms * kMaxDim] = {};
    float Ainv_[kMaxArms * kMaxDim] = {};
    float b_[kMaxArms * kMaxDim] = {};
};

} // namespace octulip::ai
