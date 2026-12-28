#pragma once

#include "include/config.hpp"
#include "simd/data_structs.hpp"
#include <hwy/highway.h>
#include <cstddef>
#include <cmath>

namespace octulip::math {

HWY_BEFORE_NAMESPACE();
namespace hwy = hwy::HWY_NAMESPACE;
inline void NormalizeVec3SOA(Vec3SOA& data, size_t count) noexcept {
    const hwy::ScalableTag<float> d;
    const size_t N = Lanes(d);
    size_t i = 0;

    // SIMD Döngüsü (Newton-Raphson ile Tam Noktasal Hesaplama)
    for (; i + N <= count; i += N) {
        auto vx = LoadU(d, &data.x[i]);
        auto vy = LoadU(d, &data.y[i]);
        auto vz = LoadU(d, &data.z[i]);

        auto len_sq = Mul(vx, vx);
        len_sq = Add(len_sq, Mul(vy, vy));
        len_sq = Add(len_sq, Mul(vz, vz));

        const auto valid = Gt(len_sq, Set(d, 1e-12f));
        const auto safe_len_sq = IfThenElse(valid, len_sq, Set(d, 1.0f));

        // 1. Yaklaşık değer (Hızlı)
        auto inv_len = ApproximateReciprocalSqrt(safe_len_sq);

        // 2. Newton-Raphson İterasyonu (Kesinliği garantiler)
        // inv_len = inv_len * (1.5 - 0.5 * len_sq * inv_len * inv_len)
        auto half = Mul(inv_len, Set(d, 0.5));
        auto three_half = Sub(Set(d, 1.5), Mul(Mul(safe_len_sq, half), inv_len));
        inv_len = Mul(inv_len, three_half);

        const auto zero = Zero(d);
        vx = IfThenElse(valid, Mul(vx, inv_len), zero);
        vy = IfThenElse(valid, Mul(vy, inv_len), zero);
        vz = IfThenElse(valid, Mul(vz, inv_len), zero);

        StoreU(vx, d, &data.x[i]);
        StoreU(vy, d, &data.y[i]);
        StoreU(vz, d, &data.z[i]);
    }

    // Kuyruk İşleme (Tail Handling)
    for (; i < count; ++i) {
        float vx = data.x[i];
        float vy = data.y[i];
        float vz = data.z[i];

        float len_sq = vx * vx + vy * vy + vz * vz;
        if (len_sq > 1e-12f) {
            float inv_len = 1.0f / std::sqrt(len_sq);
            data.x[i] = vx * inv_len;
            data.y[i] = vy * inv_len;
            data.z[i] = vz * inv_len;
        } else {
            data.x[i] = 0.0f;
            data.y[i] = 0.0f;
            data.z[i] = 0.0f;
        }
    }
}
inline void TransformPointsSOA(const Mat4& mat, Vec3SOA& data, size_t count) noexcept {
    const hwy::ScalableTag<float> d;
    const size_t N = Lanes(d);
    size_t i = 0;

    auto m0 = Set(d, mat.m[0]);  auto m1 = Set(d, mat.m[1]);  auto m2 = Set(d, mat.m[2]);  auto m3 = Set(d, mat.m[3]);
    auto m4 = Set(d, mat.m[4]);  auto m5 = Set(d, mat.m[5]);  auto m6 = Set(d, mat.m[6]);  auto m7 = Set(d, mat.m[7]);
    auto m8 = Set(d, mat.m[8]);  auto m9 = Set(d, mat.m[9]);  auto m10= Set(d, mat.m[10]); auto m11= Set(d, mat.m[11]);

    // SIMD Döngüsü
    for (; i + N <= count; i += N) {
        auto vx = LoadU(d, &data.x[i]);
        auto vy = LoadU(d, &data.y[i]);
        auto vz = LoadU(d, &data.z[i]);

        auto res_x = Add(Add(Mul(vx, m0), Mul(vy, m1)), Add(Mul(vz, m2), m3));
        auto res_y = Add(Add(Mul(vx, m4), Mul(vy, m5)), Add(Mul(vz, m6), m7));
        auto res_z = Add(Add(Mul(vx, m8), Mul(vy, m9)), Add(Mul(vz, m10), m11));

        StoreU(res_x, d, &data.x[i]);
        StoreU(res_y, d, &data.y[i]);
        StoreU(res_z, d, &data.z[i]);
    }

    // Kuyruk İşleme (Tail Handling)
    for (; i < count; ++i) {
        float vx = data.x[i];
        float vy = data.y[i];
        float vz = data.z[i];

        data.x[i] = vx * mat.m[0] + vy * mat.m[1] + vz * mat.m[2] + mat.m[3];
        data.y[i] = vx * mat.m[4] + vy * mat.m[5] + vz * mat.m[6] + mat.m[7];
        data.z[i] = vx * mat.m[8] + vy * mat.m[9] + vz * mat.m[10] + mat.m[11];
    }
}

// --- BRANCHLESS SIMD ÇARPIŞMA (COLLISION) ---
inline void SphereCollisionSOA(
    const Vec3SOA& centers1, const float* radii1,
    const Vec3SOA& centers2, const float* radii2,
    float* out_results, size_t count) noexcept
{
    const hwy::ScalableTag<float> d;
    const size_t N = Lanes(d);
    size_t i = 0;

    for (; i + N <= count; i += N) {
        auto x1 = LoadU(d, &centers1.x[i]);
        auto y1 = LoadU(d, &centers1.y[i]);
        auto z1 = LoadU(d, &centers1.z[i]);
        auto r1 = LoadU(d, &radii1[i]);

        auto x2 = LoadU(d, &centers2.x[i]);
        auto y2 = LoadU(d, &centers2.y[i]);
        auto z2 = LoadU(d, &centers2.z[i]);
        auto r2 = LoadU(d, &radii2[i]);

        auto dx = Sub(x2, x1);
        auto dy = Sub(y2, y1);
        auto dz = Sub(z2, z1);

        auto dist_sq = Add(Add(Mul(dx, dx), Mul(dy, dy)), Mul(dz, dz));
        auto r_sum = Add(r1, r2);

        auto mask = Le(dist_sq, Mul(r_sum, r_sum));
        auto res = IfThenElse(mask, Set(d, 1.0f), Set(d, 0.0f));
        StoreU(res, d, &out_results[i]);
    }

    // Kuyruk İşleme (Tail Handling)
    for (; i < count; ++i) {
        float dx = centers2.x[i] - centers1.x[i];
        float dy = centers2.y[i] - centers1.y[i];
        float dz = centers2.z[i] - centers1.z[i];
        float dist_sq = dx * dx + dy * dy + dz * dz;
        float r_sum = radii1[i] + radii2[i];
        out_results[i] = (dist_sq <= r_sum * r_sum) ? 1.0f : 0.0f;
    }
}

inline void AoSToSoA(const float* aos_data, size_t count, float* out_x, float* out_y, float* out_z) noexcept {
    for (size_t i = 0; i < count; ++i) {
        out_x[i] = aos_data[i * 3];
        out_y[i] = aos_data[i * 3 + 1];
        out_z[i] = aos_data[i * 3 + 2];
    }
}

inline void SoAToAOS(const float* in_x, const float* in_y, const float* in_z, size_t count, float* out_aos_data) noexcept {
    for (size_t i = 0; i < count; ++i) {
        out_aos_data[i * 3] = in_x[i];
        out_aos_data[i * 3 + 1] = in_y[i];
        out_aos_data[i * 3 + 2] = in_z[i];
    }
}

HWY_AFTER_NAMESPACE();

} // namespace octulip::math
