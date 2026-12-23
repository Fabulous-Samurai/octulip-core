#include "../simd/vector_ops.hpp"

// Highway dinamik hedefleme tanımları
#ifndef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "simd/vector_ops.cpp"
#endif
#include "hwy/foreach_target.h"
#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace octulip::simd::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;

// 1. Yerinde (In-Place) XOR Maskeleme Kernel'ı
void InPlaceXorMask(uint8_t* HWY_RESTRICT data, size_t size, uint8_t mask_val) {
    const hn::ScalableTag<uint8_t> d;
    const size_t N = hn::Lanes(d);
    const auto mask_vec = hn::Set(d, mask_val);

    size_t i = 0;
    for (; i + N <= size; i += N) {
        auto v = hn::Load(d, data + i);
        v = hn::Xor(v, mask_vec);
        hn::Store(v, d, data + i);
    }

    for (; i < size; ++i) {
        data[i] ^= mask_val;
    }
}

// 2. Yerinde (In-Place) Float32 FMA Kernel'ı
void InPlaceFmaF32(float* HWY_RESTRICT data, size_t count, float scale, float bias) {
    const hn::ScalableTag<float> d;
    const size_t N = hn::Lanes(d);
    const auto scale_vec = hn::Set(d, scale);
    const auto bias_vec  = hn::Set(d, bias);

    size_t i = 0;
    for (; i + N <= count; i += N) {
        auto v = hn::Load(d, data + i);
        v = hn::MulAdd(v, scale_vec, bias_vec);
        hn::Store(v, d, data + i);
    }

    for (; i < count; ++i) {
        data[i] = (data[i] * scale) + bias;
    }
}

} // namespace octulip::simd::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace octulip::simd {

HWY_EXPORT(InPlaceXorMask);
HWY_EXPORT(InPlaceFmaF32);

void apply_xor_mask(core::BankPayload* bank, uint8_t mask_val) noexcept {
    HWY_DYNAMIC_DISPATCH(InPlaceXorMask)(bank->data, core::BankPayload::USABLE_DATA_SIZE, mask_val);
}

void apply_fma_f32(core::BankPayload* bank, float scale, float bias) noexcept {
    constexpr size_t float_count = core::BankPayload::USABLE_DATA_SIZE / sizeof(float);
    auto* float_ptr = reinterpret_cast<float*>(bank->data);
    HWY_DYNAMIC_DISPATCH(InPlaceFmaF32)(float_ptr, float_count, scale, bias);
}

} // namespace octulip::simd
#endif
