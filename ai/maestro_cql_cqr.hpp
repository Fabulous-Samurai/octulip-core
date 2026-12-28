#pragma once

// ============================================================================
// ai/maestro_cql_cqr.hpp — CQL + CQR Akilli Ceza/Odul ve Belirsizlik Katmani
//
//   - CQL (Conservative Q-Learning): Az gorulen / riskli uzman rotalarina
//     log-sum-exp muhafazakar cezasi uygular, DuckDB gecmisinden ogrenir.
//   - CQR (Conformalized Quantile Regression): Gecikme icin kalibre edilmis
//     [q_lo, q_hi] +/- conformal_q guven araligi uretir. Ust sinir WCET
//     butcesini asarsa MaestroPetriNet'e inhibitor cezasi bildirir.
//
// Tamamen sifir-heap, standard-layout POD dostu tasarim.
// ============================================================================

#include "include/config.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <type_traits>

namespace octulip::ai {

template <typename T>
concept DeterministicPod = std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>;

template <typename Ctx, size_t Dim>
concept ContextArray = requires(const Ctx& c, size_t i) {
    { c[i] } -> std::convertible_to<float>;
} && (std::tuple_size_v<Ctx> == Dim);

struct alignas(32) CqlCqrDecision {
    uint8_t best_expert{0};
float   cql_q_value{0.0f};
float   cqr_lower_us{0.0f};
float   cqr_upper_us{0.0f};
bool    budget_violated{false};
};
static_assert(DeterministicPod<CqlCqrDecision>);

class MaestroCqlCqr {
    public:
    static constexpr size_t kFeatures   = 4;   // [bias, ram_util, load_norm, prev_lat_norm]
    static constexpr size_t kCalibCap   = 128; // Son N kalibrasyon artigi (finite-sample CQR)
    static constexpr uint8_t kNoExpert  = 0xFFu;

    explicit MaestroCqlCqr(float cql_alpha = 0.5f,
                           float gamma = 0.90f,
                           float lr = 0.05f,
                           float target_alpha = 0.10f) noexcept
    : cql_alpha_(std::clamp(cql_alpha, 0.0f, 1.0f)),
      gamma_(gamma),
      lr_(lr),
      target_alpha_(std::clamp(target_alpha, 0.0f, 1.0f)) {
        reset();
    }

    void reset() noexcept {
        for (size_t e = 0; e < core::POOL_COUNT; ++e) {
            q_weights_[e] = {0.5f, -0.2f, -0.2f, -0.2f};
            visit_counts_[e] = 0;
        }
        w_lo_ = {100.0f, 50.0f, 50.0f, 200.0f};
        w_hi_ = {300.0f, 150.0f, 150.0f, 600.0f};
        calib_scores_.fill(0.0f);
        calib_count_  = 0;
        calib_cursor_ = 0;
        conformal_q_  = 50.0f;
    }

    // CQR: Alt ve ust kantil tahmini + konformal kalibrasyon genislemesi
    template <ContextArray<kFeatures> Ctx>
    [[nodiscard]] std::pair<float, float> predict_latency_interval(const Ctx& ctx) const noexcept {
        float q_lo = 0.0f, q_hi = 0.0f;
        for (size_t i = 0; i < kFeatures; ++i) {
            q_lo += w_lo_[i] * ctx[i];
            q_hi += w_hi_[i] * ctx[i];
        }
        if (q_lo > q_hi) std::swap(q_lo, q_hi);
        return {std::max(0.0f, q_lo - conformal_q_), q_hi + conformal_q_};
    }

    // CQL: Q(ctx, expert) degeri
    template <ContextArray<kFeatures> Ctx>
    [[nodiscard]] float q_value(uint8_t expert, const Ctx& ctx) const noexcept {
        const auto& w = q_weights_[expert & 0x07u];
        float q = 0.0f;
        for (size_t i = 0; i < kFeatures; ++i) q += w[i] * ctx[i];
        return q;
    }

    // Karar: CQR ust siniri WCET butcesini asmayan uzmanlar arasindan CQL ile sec
    template <ContextArray<kFeatures> Ctx>
    [[nodiscard]] CqlCqrDecision select_expert(const Ctx& ctx,
                                               uint8_t isolated_mask,
                                               float wcet_budget_us) const noexcept {
        const auto [lo_us, hi_us] = predict_latency_interval(ctx);
        CqlCqrDecision dec{};
        dec.cqr_lower_us    = lo_us;
        dec.cqr_upper_us    = hi_us;
        dec.budget_violated = (hi_us > wcet_budget_us);

        float best_score = -1e30f;
        uint8_t best_e = kNoExpert;
        bool found = false;
        for (uint8_t e = 0; e < core::POOL_COUNT; ++e) {
            if (isolated_mask & (1u << e)) continue;
            // CQL muhafazakar belirsizlik cezasi: az ziyaret edilen kola ceza
            const float novelty_pen = cql_alpha_ / std::sqrt(1.0f + static_cast<float>(visit_counts_[e]));
            const float score = q_value(e, ctx) - novelty_pen;
            if (!found || score > best_score) {
                best_score = score;
                best_e = e;
                found = true;
            }
        }
        dec.best_expert = found ? best_e : kNoExpert;
        dec.cql_q_value = found ? best_score : -1e30f;
        return dec;
    }

    // Geri besleme: CQL (Bellman + log-sum-exp muhafazakar ceza) + CQR (pinball + conformal)
    template <ContextArray<kFeatures> Ctx>
    void observe(uint8_t chosen_expert,
                 const Ctx& ctx,
                 const Ctx& next_ctx,
                 float observed_latency_us,
                 float reward) noexcept {
        const uint8_t e = chosen_expert & 0x07u;
        ++visit_counts_[e];

        // 1) CQR Pinball Loss (q_lo: tau=0.05, q_hi: tau=0.95) + Konformal kalibrasyon
        float pred_lo = 0.0f, pred_hi = 0.0f;
        for (size_t i = 0; i < kFeatures; ++i) {
            pred_lo += w_lo_[i] * ctx[i];
            pred_hi += w_hi_[i] * ctx[i];
        }
        const float err_lo = observed_latency_us - pred_lo;
        const float err_hi = observed_latency_us - pred_hi;
        const float g_lo   = (err_lo >= 0.0f) ? 0.05f : -0.95f;
        const float g_hi   = (err_hi >= 0.0f) ? 0.95f : -0.05f;

        // CQR non-conformity skoru: max(q_lo - y, y - q_hi)
        const float score = std::max(pred_lo - observed_latency_us, observed_latency_us - pred_hi);
        calib_scores_[calib_cursor_] = score;
        calib_cursor_ = (calib_cursor_ + 1) % kCalibCap;
        if (calib_count_ < kCalibCap) ++calib_count_;
        recompute_conformal_quantile();

        const float q_lr = 0.05f;
        for (size_t i = 0; i < kFeatures; ++i) {
            w_lo_[i] += q_lr * g_lo * ctx[i];
            w_hi_[i] += q_lr * g_hi * ctx[i];
        }

        // 2) CQL Bellman + Conservative Penalty:
        //    dQ/dw = (target - Q(s,e))*ctx - cql_alpha * (softmax_e - 1)*ctx
        float max_next_q = -1e30f;
        for (uint8_t a = 0; a < core::POOL_COUNT; ++a) {
            max_next_q = std::max(max_next_q, q_value(a, next_ctx));
        }
        const float target = reward + gamma_ * max_next_q;
        const float cur_q  = q_value(e, ctx);
        const float td_err = target - cur_q;

        // Softmax olasiliklari (CQL log-sum-exp gradyani)
        std::array<float, core::POOL_COUNT> qs{};
        float max_q = -1e30f;
        for (uint8_t a = 0; a < core::POOL_COUNT; ++a) {
            qs[a] = q_value(a, ctx);
            if (qs[a] > max_q) max_q = qs[a];
        }
        float sum_exp = 0.0f;
        for (uint8_t a = 0; a < core::POOL_COUNT; ++a) {
            qs[a] = std::exp(std::clamp(qs[a] - max_q, -20.0f, 20.0f));
            sum_exp += qs[a];
        }

        for (uint8_t a = 0; a < core::POOL_COUNT; ++a) {
            const float prob_a = qs[a] / sum_exp;
            const float cql_grad = (a == e) ? (1.0f - prob_a) : (-prob_a);
            const float td_grad  = (a == e) ? td_err : 0.0f;
            for (size_t i = 0; i < kFeatures; ++i) {
                q_weights_[a][i] += lr_ * (td_grad + cql_alpha_ * cql_grad) * ctx[i];
                q_weights_[a][i] = std::clamp(q_weights_[a][i], -10.0f, 10.0f);
            }
        }
    }

    [[nodiscard]] float conformal_quantile() const noexcept { return conformal_q_; }
    [[nodiscard]] uint32_t visits(uint8_t expert) const noexcept { return visit_counts_[expert & 0x07u]; }

    private:
    void recompute_conformal_quantile() noexcept {
        if (calib_count_ == 0) return;
        std::array<float, kCalibCap> sorted{};
        for (size_t i = 0; i < calib_count_; ++i) sorted[i] = calib_scores_[i];
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(calib_count_));

        const double q_level = std::clamp(
            (1.0 - static_cast<double>(target_alpha_)) *
                (1.0 + 1.0 / static_cast<double>(calib_count_)),
            0.0, 1.0);
        const auto ord = static_cast<size_t>(
            std::ceil(q_level * static_cast<double>(calib_count_)));
        const size_t idx = (ord == 0) ? 0 : std::min(calib_count_ - 1, ord - 1);
        conformal_q_ = sorted[idx];
    }

    float cql_alpha_;
    float gamma_;
    float lr_;
    float target_alpha_;

    std::array<std::array<float, kFeatures>, core::POOL_COUNT> q_weights_{};
    std::array<uint32_t, core::POOL_COUNT> visit_counts_{};

std::array<float, kFeatures> w_lo_{};
std::array<float, kFeatures> w_hi_{};
std::array<float, kCalibCap> calib_scores_{};
size_t calib_count_{0};
size_t calib_cursor_{0};
float  conformal_q_{50.0f};
};

} // namespace octulip::ai
