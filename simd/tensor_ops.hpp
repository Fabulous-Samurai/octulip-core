#pragma once

#include "include/config.hpp"
#include "include/payload.hpp"
#include <cstddef>

namespace octulip::simd {

// RMSNorm: out[i] = (x[i] / sqrt(mean(x^2) + eps)) * weight[i]
void apply_rmsnorm(
    float* out,
    const float* in,
    const float* weight,
    size_t dim,
    float eps = 1e-5f
) noexcept;

// GEMV: out[m] = sum_k (A[m][k] * x[k]) + bias[m]
// A matrisi satır-öncelikli (row-major): M x K
void apply_gemv_f32(
    float* out,
    const float* matrix_a,
    const float* vec_x,
    const float* bias,
    size_t rows_m,
    size_t cols_k
) noexcept;

} // namespace octulip::simd
