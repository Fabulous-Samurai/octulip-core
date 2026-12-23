#include "simd/tensor_ops.hpp"
#include <cmath>

#ifndef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "simd/tensor_ops.cpp"
#endif
#include "hwy/foreach_target.h"
#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace octulip::simd::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;

// 1. RMSNorm Vektörize Çekirdeği
void KernelRMSNorm(
    float* HWY_RESTRICT out,
    const float* HWY_RESTRICT in,
    const float* HWY_RESTRICT weight,
    size_t dim,
    float eps
) {
    const hn::ScalableTag<float> d;
    const size_t N = hn::Lanes(d);

    // Kareler toplamı hesabı
    auto sum_sq_vec = hn::Zero(d);
    size_t i = 0;
    for (; i + N <= dim; i += N) {
        const auto x = hn::Load(d, in + i);
        sum_sq_vec = hn::MulAdd(x, x, sum_sq_vec);
    }
    float sum_sq = hn::ReduceSum(d, sum_sq_vec);

    // Kalan kuyruk
    for (; i < dim; ++i) {
        sum_sq += in[i] * in[i];
    }

    const float mean_sq = sum_sq / static_cast<float>(dim);
    const float inv_rms = 1.0f / std::sqrt(mean_sq + eps);
    const auto inv_rms_vec = hn::Set(d, inv_rms);

    // Normalizasyon ve ağırlık ölçekleme
    i = 0;
    for (; i + N <= dim; i += N) {
        const auto x = hn::Load(d, in + i);
        const auto w = hn::Load(d, weight + i);
        const auto norm = hn::Mul(hn::Mul(x, inv_rms_vec), w);
        hn::Store(norm, d, out + i);
    }
    for (; i < dim; ++i) {
        out[i] = (in[i] * inv_rms) * weight[i];
    }
}

// 2. GEMV Vektörize Çekirdeği
void KernelGemvF32(
    float* HWY_RESTRICT out,
    const float* HWY_RESTRICT matrix_a,
    const float* HWY_RESTRICT vec_x,
    const float* HWY_RESTRICT bias,
    size_t rows_m,
    size_t cols_k
) {
    const hn::ScalableTag<float> d;
    const size_t N = hn::Lanes(d);

    for (size_t r = 0; r < rows_m; ++r) {
        const float* row_a = matrix_a + (r * cols_k);
        auto acc = hn::Zero(d);

        size_t c = 0;
        for (; c + N <= cols_k; c += N) {
            const auto va = hn::Load(d, row_a + c);
            const auto vx = hn::Load(d, vec_x + c);
            acc = hn::MulAdd(va, vx, acc);
        }

        float dot = hn::ReduceSum(d, acc);
        for (; c < cols_k; ++c) {
            dot += row_a[c] * vec_x[c];
        }

        if (bias) {
            dot += bias[r];
        }
        out[r] = dot;
    }
}

} // namespace octulip::simd::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace octulip::simd {

HWY_EXPORT(KernelRMSNorm);
HWY_EXPORT(KernelGemvF32);

void apply_rmsnorm(
    float* out,
    const float* in,
    const float* weight,
    size_t dim,
    float eps
) noexcept {
    HWY_DYNAMIC_DISPATCH(KernelRMSNorm)(out, in, weight, dim, eps);
}

void apply_gemv_f32(
    float* out,
    const float* matrix_a,
    const float* vec_x,
    const float* bias,
    size_t rows_m,
    size_t cols_k
) noexcept {
    HWY_DYNAMIC_DISPATCH(KernelGemvF32)(out, matrix_a, vec_x, bias, rows_m, cols_k);
}

} // namespace octulip::simd
#endif
