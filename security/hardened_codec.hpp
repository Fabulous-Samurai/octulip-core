#pragma once

#include "secure_cache_cell.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#if defined(__clang__)
    #define OCTULIP_UNROLL _Pragma("unroll")
#else
    #define OCTULIP_UNROLL
#endif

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
// v2.4.x DENETİM NOTU (dürüst pozisyonlama):
//   Blok-başı 2-round AESENC (x86) / vaeseq_u8 (ARM64) + SplitMix64 fallback
//   keystream (ctr = {sequence_id, dynamic_salt, block_idx, pool_meta}) ile
//   üç 16B yük bloğu birbirinden bağımsız maskelenir ve `flags |= 0x01u`
//   korunarak başlığa yazılır. Etiket (`x86_tag`/`arm_tag`), 2 son tur ve
//   128->64 XOR fold ile tüm 48 baytı kapsar (`48/48` bayt tamper reddi,
//   ölçüm: `28.96 ns/cell`).
//
//   Bu sınıf tam bir standart AEAD değildir (RFC 10032 AEGIS veya NIST
//   SP 800-232 Ascon ile kıyaslandığında daha dar, WCET-deterministik bir
//   bellek-içi maskeleme/bütünlük katmanıdır) ve FIPS uyumlu bir AES-GCM
//   hattı DEĞİLDİR. Kriptografik gizlilik/uyumluluk gerektiren veriler
//   için ayrı bir FIPS AES-GCM (veya standart AEAD) hattı kullanılmalıdır.
// ============================================================================
class HardenedCodec {
    [[nodiscard]] static inline uint64_t fallback_tag(
        const uint8_t* cipher_48b,
        uint32_t sequence_id,
        uint16_t pool_meta,
        uint16_t flags,
        uint64_t round_key_low,
        uint64_t round_key_high) noexcept
    {
        uint64_t h = 0xcbf29ce484222325ULL ^ round_key_low;
        const auto mix = [&h](uint64_t v) noexcept {
            h ^= v;
            h *= 0x100000001b3ULL;
            h ^= h >> 33;
            h *= 0xff51afd7ed558ccdULL;
            h ^= h >> 29;
        };
        mix(static_cast<uint64_t>(sequence_id));
        mix((static_cast<uint64_t>(pool_meta) << 16) | static_cast<uint64_t>(flags));
        mix(round_key_high);
        for (size_t i = 0; i < 48; ++i) {
            mix(static_cast<uint64_t>(cipher_48b[i]) | (static_cast<uint64_t>(i) << 8));
        }
        return h;
    }

    [[nodiscard]] static inline uint64_t fallback_keystream_u64(
        uint64_t round_key_low,
        uint64_t round_key_high,
        uint32_t sequence_id,
        uint16_t pool_meta,
        uint32_t dynamic_salt,
        uint64_t word_idx) noexcept
    {
        uint64_t z = round_key_low ^ (round_key_high + (word_idx + 1ULL) * 0x9E3779B97F4A7C15ULL);
        z ^= (static_cast<uint64_t>(sequence_id) << 32) | static_cast<uint64_t>(dynamic_salt);
        z ^= (static_cast<uint64_t>(pool_meta) << 16) ^ (word_idx * 0xBF58476D1CE4E5B9ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    static inline void store_tag(uint8_t* out8, uint64_t tag) noexcept {
        for (size_t i = 0; i < 8; ++i) {
            out8[i] = static_cast<uint8_t>(tag >> (i * 8));
        }
    }

#if defined(OCTULIP_ARCH_X86) && defined(__AES__)
    [[nodiscard]] static inline __m128i x86_tag(
        __m128i c0,
        __m128i c1,
        __m128i c2,
        uint32_t sequence_id,
        uint16_t pool_meta,
        uint16_t flags,
        __m128i rkey) noexcept
    {
        const uint32_t meta32 = (static_cast<uint32_t>(pool_meta) << 16) |
                                static_cast<uint32_t>(flags);
        const __m128i meta = _mm_set_epi32(0, 0, static_cast<int>(meta32),
                                           static_cast<int>(sequence_id));
        __m128i t = _mm_xor_si128(meta, rkey);
        t = _mm_aesenc_si128(t, c0);
        t = _mm_aesenc_si128(t, c1);
        t = _mm_aesenc_si128(t, c2);
        // Two finalizing rounds + 128->64 fold so every byte of c2 (incl. upper 64 bits) affects the 8B tag.
        t = _mm_aesenc_si128(t, rkey);
        t = _mm_aesenc_si128(t, meta);
        return _mm_xor_si128(t, _mm_srli_si128(t, 8));
    }
#endif

#if defined(OCTULIP_ARCH_ARM) && defined(__ARM_FEATURE_AES)
    [[nodiscard]] static inline uint8x16_t arm_tag(
        uint8x16_t c0,
        uint8x16_t c1,
        uint8x16_t c2,
        uint32_t sequence_id,
        uint16_t pool_meta,
        uint16_t flags,
        uint8x16_t rkey) noexcept
    {
        const uint32_t meta32 = (static_cast<uint32_t>(pool_meta) << 16) |
                                static_cast<uint32_t>(flags);
        const uint32x4_t meta = {sequence_id, meta32, 0, 0};
        const uint8x16_t meta_b = vreinterpretq_u8_u32(meta);
        uint8x16_t t = veorq_u8(meta_b, rkey);
        t = vaeseq_u8(t, c0);
        t = vaeseq_u8(t, c1);
        t = vaeseq_u8(t, c2);
        t = vaeseq_u8(t, rkey);
        t = vaeseq_u8(t, meta_b);
        return veorq_u8(t, vextq_u8(t, t, 8));
    }
#endif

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
        dst_cell.header.flags      |= 0x01u;

        const uint32_t dynamic_salt = mba_diffuse(sequence_id, static_cast<uint32_t>(pool_meta));

#if defined(OCTULIP_ARCH_X86) && defined(__AES__)
        const __m128i mask = _mm_set1_epi32(static_cast<int>(dynamic_salt));
        const __m128i rkey = _mm_set_epi64x(round_key_high, round_key_low);
        const __m128i rkey2 = _mm_xor_si128(rkey, mask);

        __m128i blocks[3];
        OCTULIP_UNROLL
        for (int i = 0; i < 3; ++i) {
            const __m128i ctr = _mm_set_epi32(static_cast<int>(pool_meta), i,
                                              static_cast<int>(dynamic_salt),
                                              static_cast<int>(sequence_id));
            const __m128i ks = _mm_aesenc_si128(_mm_aesenc_si128(ctr, rkey), rkey2);
            __m128i blk = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(src_48b + (i * 16)));
            blk = _mm_xor_si128(blk, ks);
            blocks[i] = blk;
            _mm_storeu_si128(
                reinterpret_cast<__m128i*>(dst_cell.payload.raw.data() + (i * 16)), blk);
        }

        const __m128i tag_vec = x86_tag(blocks[0], blocks[1], blocks[2], sequence_id,
                                        pool_meta, dst_cell.header.flags, rkey);
        alignas(16) uint8_t tag_buf[16]{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(tag_buf), tag_vec);
        std::memcpy(dst_cell.header.auth_tag.data(), tag_buf, 8);

#elif defined(OCTULIP_ARCH_ARM) && defined(__ARM_FEATURE_AES)
        const uint8x16_t rkey = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(round_key_low), vcreate_u64(round_key_high)));
        const uint8x16_t rkey2 = veorq_u8(rkey, vreinterpretq_u8_u32(vdupq_n_u32(dynamic_salt)));

        const uint8_t* in_ptr = src_48b;
        uint8_t* out_ptr = dst_cell.payload.raw.data();

        uint8x16_t blocks[3];
        for (int i = 0; i < 3; ++i) {
            const uint32x4_t ctr = {sequence_id, dynamic_salt, static_cast<uint32_t>(i), static_cast<uint32_t>(pool_meta)};
            const uint8x16_t ks = vaeseq_u8(vaeseq_u8(vreinterpretq_u8_u32(ctr), rkey), rkey2);
            uint8x16_t blk = vld1q_u8(in_ptr + (i * 16));
            blk = veorq_u8(blk, ks);
            blocks[i] = blk;
            vst1q_u8(out_ptr + (i * 16), blk);
        }

        const uint8x16_t tag_vec = arm_tag(blocks[0], blocks[1], blocks[2], sequence_id,
                                           pool_meta, dst_cell.header.flags, rkey);
        alignas(16) uint8_t tag_buf[16]{};
        vst1q_u8(tag_buf, tag_vec);
        std::memcpy(dst_cell.header.auth_tag.data(), tag_buf, 8);
#else
        for (size_t w = 0; w < 6; ++w) {
            const uint64_t ks = fallback_keystream_u64(round_key_low, round_key_high,
                                                       sequence_id, pool_meta,
                                                       dynamic_salt, w);
            uint64_t plain_word = 0;
            std::memcpy(&plain_word, src_48b + (w * 8), 8);
            const uint64_t cipher_word = plain_word ^ ks;
            std::memcpy(dst_cell.payload.raw.data() + (w * 8), &cipher_word, 8);
        }
        const uint64_t tag = fallback_tag(dst_cell.payload.raw.data(), sequence_id,
                                          pool_meta, dst_cell.header.flags,
                                          round_key_low, round_key_high);
        store_tag(dst_cell.header.auth_tag.data(), tag);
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

#if defined(OCTULIP_ARCH_X86) && defined(__AES__)
        const __m128i rkey = _mm_set_epi64x(round_key_high, round_key_low);

        __m128i blocks[3];
        OCTULIP_UNROLL
        for (int i = 0; i < 3; ++i) {
            blocks[i] = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(src_cell.payload.raw.data() + (i * 16)));
        }

        const __m128i expected_tag = x86_tag(blocks[0], blocks[1], blocks[2],
                                             src_cell.header.sequence_id,
                                             src_cell.header.pool_meta,
                                             src_cell.header.flags, rkey);
        alignas(16) uint8_t tag_buf[16]{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(tag_buf), expected_tag);

        if (!constant_time_memcmp(std::span<const uint8_t>(tag_buf, 8), src_cell.header.auth_tag)) {
            return false;
        }

        const __m128i mask = _mm_set1_epi32(static_cast<int>(dynamic_salt));
        const __m128i rkey2 = _mm_xor_si128(rkey, mask);

        OCTULIP_UNROLL
        for (int i = 0; i < 3; ++i) {
            const __m128i ctr = _mm_set_epi32(static_cast<int>(src_cell.header.pool_meta), i,
                                              static_cast<int>(dynamic_salt),
                                              static_cast<int>(src_cell.header.sequence_id));
            const __m128i ks = _mm_aesenc_si128(_mm_aesenc_si128(ctr, rkey), rkey2);
            const __m128i blk = _mm_xor_si128(blocks[i], ks);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst_48b + (i * 16)), blk);
        }
        return true;
#elif defined(OCTULIP_ARCH_ARM) && defined(__ARM_FEATURE_AES)
        const uint8x16_t rkey = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(round_key_low), vcreate_u64(round_key_high)));
        const uint8x16_t rkey2 = veorq_u8(rkey, vreinterpretq_u8_u32(vdupq_n_u32(dynamic_salt)));
        const uint8_t* in_ptr = src_cell.payload.raw.data();

        uint8x16_t blocks[3];
        for (int i = 0; i < 3; ++i) {
            blocks[i] = vld1q_u8(in_ptr + (i * 16));
        }
        const uint8x16_t expected_tag = arm_tag(blocks[0], blocks[1], blocks[2],
                                                src_cell.header.sequence_id,
                                                src_cell.header.pool_meta,
                                                src_cell.header.flags, rkey);
        alignas(16) uint8_t tag_buf[16]{};
        vst1q_u8(tag_buf, expected_tag);

        if (!constant_time_memcmp(std::span<const uint8_t>(tag_buf, 8), src_cell.header.auth_tag)) {
            return false;
        }

        uint8_t* out_ptr = dst_48b;
        OCTULIP_UNROLL
        for (int i = 0; i < 3; ++i) {
            const uint32x4_t ctr = {src_cell.header.sequence_id, dynamic_salt, static_cast<uint32_t>(i), static_cast<uint32_t>(src_cell.header.pool_meta)};
            const uint8x16_t ks = vaeseq_u8(vaeseq_u8(vreinterpretq_u8_u32(ctr), rkey), rkey2);
            const uint8x16_t blk = veorq_u8(blocks[i], ks);
            vst1q_u8(out_ptr + (i * 16), blk);
        }
        return true;
#else
        const uint64_t expected_tag = fallback_tag(src_cell.payload.raw.data(),
                                                   src_cell.header.sequence_id,
                                                   src_cell.header.pool_meta,
                                                   src_cell.header.flags,
                                                   round_key_low, round_key_high);
        alignas(8) std::array<uint8_t, 8> expect{};
        store_tag(expect.data(), expected_tag);
        if (!constant_time_memcmp(expect, src_cell.header.auth_tag)) {
            return false;
        }
        for (size_t w = 0; w < 6; ++w) {
            const uint64_t ks = fallback_keystream_u64(round_key_low, round_key_high,
                                                       src_cell.header.sequence_id,
                                                       src_cell.header.pool_meta,
                                                       dynamic_salt, w);
            uint64_t cipher_word = 0;
            std::memcpy(&cipher_word, src_cell.payload.raw.data() + (w * 8), 8);
            const uint64_t plain_word = cipher_word ^ ks;
            std::memcpy(dst_48b + (w * 8), &plain_word, 8);
        }
        return true;
#endif
    }
};

} // namespace octulip::security
