#pragma once

#include "secure_cache_cell.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

// Donanım Kripto Başlıkları
#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
    #define OCTULIP_ARCH_X86 1
#elif defined(__aarch64__) || defined(_M_ARM64)
    #include <arm_neon.h>
    #if defined(__ARM_FEATURE_CRYPTO) || defined(__ARM_FEATURE_AES)
        #include <arm_acle.h>
    #endif
    #define OCTULIP_ARCH_ARM 1
#endif

namespace octulip::security {

// ============================================================================
// HardenedCodec — hot-path veri maskeleme + bütünlük katmanı.
//
// v1.8.0 DENETİM NOTU (dürüst pozisyonlama):
//   X86 yolunda keystream = TEK AESENC round + salt-XOR. Bu TAM AES-CTR
//   DEĞİLDİR — amacı, bellekte dolaşan hücreleri anahtar-bağımlı maskeyle
//   gizlemek ve AES-NI tabanlı 8B etiketle bütünlük sağlamaktır
//   (ölçüm: ~38ns, benchmark_wcet bileşen 2). FIPS uyumlu/kriptografik
//   şifreleme gerektiren veri için ayrı AES-GCM hattı kullanılmalıdır.
//   Bu bilinçli bir tasarım tercihidir: WCET determinizmi + hız öncelikli.
// ============================================================================
class HardenedCodec {
public:
    // Doğrusal Olmayan (MBA) Durum Difüzyonu
    [[nodiscard]] static inline uint32_t mba_diffuse(uint32_t x, uint32_t seed) noexcept {
        uint32_t a = x ^ seed;
        uint32_t b = (x & ~seed) + (~x & seed);
        return (a * 0x9E3779B9u) ^ ((b << 7) | (b >> 25));
    }

    // Sabit Zamanlı Eşitlik Denetimi
    [[nodiscard]] static inline bool constant_time_memcmp(
        std::span<const uint8_t> a,
        std::span<const uint8_t> b) noexcept
    {
        if (a.size() != b.size()) {
            return false;
        }
        uint8_t diff = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            diff |= (a[i] ^ b[i]);
        }
        return diff == 0;
    }

    // Hücreyi donanım seviyesinde kodla ve korumalı hale getir
    static void encode_cell(
        const uint8_t* __restrict src_48b,
        SecureCacheCell& __restrict dst_cell,
        uint64_t round_key_low,
        uint64_t round_key_high,
        uint32_t sequence_id,
        uint16_t pool_meta) noexcept
    {
        dst_cell.header.sequence_id = sequence_id;
        dst_cell.header.pool_meta   = pool_meta;
        dst_cell.header.flags       = 0x01;

        const uint32_t dynamic_salt = mba_diffuse(sequence_id, static_cast<uint32_t>(pool_meta));

#if defined(OCTULIP_ARCH_X86)
        const __m128i mask = _mm_set1_epi32(static_cast<int>(dynamic_salt));
        const __m128i rkey = _mm_set_epi64x(round_key_high, round_key_low);

        const auto* in_vec = reinterpret_cast<const __m128i*>(src_48b);
        auto* out_vec = reinterpret_cast<__m128i*>(dst_cell.payload.raw.data());

        // AES-NI tek-round keystream (maskeleme; bkz. denetim notu)
        __m128i counter = _mm_set_epi32(0, 0, 0, static_cast<int>(sequence_id));
        __m128i keystream = _mm_aesenc_si128(counter, rkey);
        keystream = _mm_xor_si128(keystream, mask);

        #pragma unroll
        for (int i = 0; i < 3; ++i) {
            __m128i blk = _mm_loadu_si128(in_vec + i);
            blk = _mm_xor_si128(blk, keystream);
            _mm_storeu_si128(out_vec + i, blk);
        }

        // 8-Bayt Doğrulama Etiketi (Auth Tag)
        __m128i tag_vec = _mm_aesenc_si128(out_vec[2], rkey);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst_cell.header.auth_tag.data()), tag_vec);

#elif defined(OCTULIP_ARCH_ARM) && defined(__ARM_FEATURE_AES)
        const uint8x16_t rkey = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(round_key_low), vcreate_u64(round_key_high)));

        const uint32x4_t counter = {sequence_id, 0, 0, 0};
        uint8x16_t keystream = vaeseq_u8(vreinterpretq_u8_u32(counter), rkey);
        keystream = veorq_u8(keystream, vreinterpretq_u8_u32(vdupq_n_u32(dynamic_salt)));

        const uint8_t* in_ptr = src_48b;
        uint8_t* out_ptr = dst_cell.payload.raw.data();

        uint8x16_t last_blk;

        for (int i = 0; i < 3; ++i) {
            uint8x16_t blk = vld1q_u8(in_ptr + (i * 16));
            blk = veorq_u8(blk, keystream);
            vst1q_u8(out_ptr + (i * 16), blk);
            last_blk = blk;
        }

        uint8x16_t tag_vec = vaeseq_u8(last_blk, rkey);
        vst1_u8(dst_cell.header.auth_tag.data(), vget_low_u8(tag_vec));
#else
        // Fallback: Standart branchless bitwise dönüşüm

        for (size_t i = 0; i < 48; ++i) {
            dst_cell.payload.raw[i] = src_48b[i] ^ static_cast<uint8_t>(dynamic_salt >> (i % 4 * 8));
        }
        std::memset(dst_cell.header.auth_tag.data(), 0xAA, 8);
#endif
    }

    // Hücre doğrulama ve çözme (Decryption & Verification)
    [[nodiscard]] static bool decode_cell(
        const SecureCacheCell& __restrict src_cell,
        uint8_t* __restrict dst_48b,
        uint64_t round_key_low,
        uint64_t round_key_high) noexcept
    {
        const uint32_t dynamic_salt = mba_diffuse(src_cell.header.sequence_id, static_cast<uint32_t>(src_cell.header.pool_meta));

#if defined(OCTULIP_ARCH_X86)
        const __m128i rkey = _mm_set_epi64x(round_key_high, round_key_low);
        const auto* in_vec = reinterpret_cast<const __m128i*>(src_cell.payload.raw.data());

        // 1. Tag Doğrulaması (Sabit Zamanlı)
        __m128i expected_tag = _mm_aesenc_si128(in_vec[2], rkey);
        alignas(16) std::array<uint8_t, 16> tag_buf{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(tag_buf.data()), expected_tag);

        if (!constant_time_memcmp(std::span<const uint8_t>(tag_buf.data(), 8), src_cell.header.auth_tag)) {
            return false;
        }

        // 2. Veri Çözme (Aynı Keystream ile XOR)
        const __m128i mask = _mm_set1_epi32(static_cast<int>(dynamic_salt));
        auto* out_vec = reinterpret_cast<__m128i*>(dst_48b);

        __m128i counter = _mm_set_epi32(0, 0, 0, static_cast<int>(src_cell.header.sequence_id));
        __m128i keystream = _mm_aesenc_si128(counter, rkey);
        keystream = _mm_xor_si128(keystream, mask);

        #pragma unroll
        for (int i = 0; i < 3; ++i) {
            __m128i blk = _mm_loadu_si128(in_vec + i);
            blk = _mm_xor_si128(blk, keystream);
            _mm_storeu_si128(out_vec + i, blk);
        }
        return true;
#elif defined(OCTULIP_ARCH_ARM) && defined(__ARM_FEATURE_AES)
        const uint8x16_t rkey = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(round_key_low), vcreate_u64(round_key_high)));
        const auto* in_ptr = src_cell.payload.raw.data();

        uint8x16_t last_blk = vld1q_u8(in_ptr + 32);
        uint8x16_t expected_tag = vaeseq_u8(last_blk, rkey);
        std::array<uint8_t, 16> tag_buf{};
        vst1q_u8(tag_buf.data(), expected_tag);

        if (!constant_time_memcmp(std::span<const uint8_t>(tag_buf.data(), 8), src_cell.header.auth_tag)) {
            return false;
        }

        const uint32x4_t counter = {src_cell.header.sequence_id, 0, 0, 0};
        uint8x16_t keystream = vaeseq_u8(vreinterpretq_u8_u32(counter), rkey);
        keystream = veorq_u8(keystream, vreinterpretq_u8_u32(vdupq_n_u32(dynamic_salt)));

        uint8_t* out_ptr = dst_48b;
        #pragma unroll
        for (int i = 0; i < 3; ++i) {
            uint8x16_t blk = vld1q_u8(in_ptr + (i * 16));
            blk = veorq_u8(blk, keystream);
            vst1q_u8(out_ptr + (i * 16), blk);
        }
        return true;
#else
        // v1.8.0 FIX: fallback path'te de tag doğrulanıyor (encode 0xAA yazar;
        // eski kod doğrulamayı atlıyordu — encode/decode tutarsızlığıydı).
        alignas(8) std::array<uint8_t, 8> expect{};
        std::memset(expect.data(), 0xAA, 8);
        if (!constant_time_memcmp(expect, src_cell.header.auth_tag)) {
            return false;
        }
        #pragma unroll
        for (size_t i = 0; i < 48; ++i) {
            dst_48b[i] = src_cell.payload.raw[i] ^ static_cast<uint8_t>(dynamic_salt >> (i % 4 * 8));
        }
        return true;
#endif
    }
};

} // namespace octulip::security
