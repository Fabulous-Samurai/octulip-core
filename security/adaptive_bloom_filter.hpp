#pragma once

#include "include/config.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <atomic>

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h>
#endif

namespace octulip::security {

// 64 Baytlık (1 L1 Cache Line) Ultra Hızlı Bloom Filter
// 7 adet 64-bit blok (448 bit) + 1 adet 64-bit seed = 56 + 8 = 64 byte
class alignas(64) AdaptiveBloomFilter {
private:
    alignas(64) std::array<uint64_t, 7> bits_{}; // 7 * 8 = 56 byte
    uint64_t seed_;                      // 8 byte
    // Toplam 64 byte (Tam 1 L1 Cache Line!)

    // AES-NI kullanarak donanımsal hashing (Çok hızlı)
#if defined(_MSC_VER)
    [[nodiscard]] __forceinline uint64_t hash(uint64_t key, uint64_t salt) const noexcept {
#else
    [[nodiscard]] __attribute__((always_inline)) inline uint64_t hash(uint64_t key, uint64_t salt) const noexcept {
#endif
#if defined(__x86_64__) || defined(_M_X64)
        __m128i k = _mm_set_epi64x(seed_, salt);
        __m128i v = _mm_set_epi64x(0, key);
        __m128i res = _mm_aesenc_si128(v, k);
        return _mm_extract_epi64(res, 0);
#else
        // Fallback (Basit ama etkili)
        uint64_t h = key ^ (seed_ + salt);
        h ^= (h >> 33);
        h *= 0xff51afd7ed558ccdULL;
        h ^= (h >> 33);
        h *= 0xc4ceb9fe1a85ec53ULL;
        h ^= (h >> 33);
        return h;
#endif
    }

public:
    explicit AdaptiveBloomFilter(uint64_t seed = 0xDEADBEEFCAFEBABEULL) noexcept : seed_(seed) {}

    // İmzayı filtreleye ekle (Kontaminasyon)
    void add(uint64_t signature) noexcept {
        uint64_t h1 = hash(signature, 0x1111111111111111ULL);
        uint64_t h2 = hash(signature, 0x2222222222222222ULL);

        // 7 adet 64-bitlik blok var (0-6)
        bits_[(h1 >> 3) % 7] |= (1ULL << (h1 & 63));
        bits_[(h2 >> 3) % 7] |= (1ULL << (h2 & 63));
    }

    // İmza burada kesinlikle YOK mu? Veya muhtemelen VAR mı?
    [[nodiscard]] bool maybe_contains(uint64_t signature) const noexcept {
        uint64_t h1 = hash(signature, 0x1111111111111111ULL);
        uint64_t h2 = hash(signature, 0x2222222222222222ULL);

        bool bit1 = (bits_[(h1 >> 3) % 7] & (1ULL << (h1 & 63))) != 0;
        bool bit2 = (bits_[(h2 >> 3) % 7] & (1ULL << (h2 & 63))) != 0;

        return bit1 && bit2;
    }

    // Filtreyi temizle
    void clear() noexcept {
        bits_.fill(0);
    }
};

} // namespace octulip::security
