#pragma once

#include "../include/config.hpp"
#include "../include/payload.hpp"
#include <cstdint>
#include <cstddef>

namespace octulip::simd {

// Dinamik olarak CPU mimarisine göre en hızlı SIMD yolunu (AVX2/AVX-512/Neon) çağırır
void apply_xor_mask(core::BankPayload* bank, uint8_t mask_val) noexcept;

void apply_fma_f32(core::BankPayload* bank, float scale, float bias) noexcept;

} // namespace octulip::simd
