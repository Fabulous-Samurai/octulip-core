#pragma once

#include "include/config.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <atomic>

#if (defined(__x86_64__) || defined(_M_X64)) && defined(__AES__)
    #include <immintrin.h>
#endif

namespace octulip::security {

// 64 Baytlık (1 L1 Cache Line) Ultra Hızlı Bloom Filter
// 7 adet 64-bit blok (448 bit) + 1 adet 64-bit seed = 56 + 8 = 64 byte
class alignas(64) AdaptiveBloomFilter {
private:
    alignas(64) std::array<std::atomic<uint64_t>, 7> bits_{}; // 7 * 8 = 56 byte
    uint64_t seed_;                      // 8 byte
    // Toplam 64 byte (Tam 1 L1 Cache Line!)

    // AES-NI kullanarak donanımsal hashing (Çok hızlı)
#if defined(_MSC_VER)
    [[nodiscard]] __forceinline uint64_t hash(uint64_t key, uint64_t salt) const noexcept {
#else
    [[nodiscard]] __attribute__((always_inline)) inline uint64_t hash(uint64_t key, uint64_t salt) const noexcept {
#endif
#if (defined(__x86_64__) || defined(_M_X64)) && defined(__AES__)
        const __m128i k = _mm_set_epi64x(seed_, salt);
        const __m128i v = _mm_set_epi64x(0, key);
        const __m128i res = _mm_aesenc_si128(v, k);
        alignas(16) uint64_t lanes[2]{};
        _mm_storeu_si128(reinterpret_cast<__m128i*>(lanes), res);
        return lanes[0];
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

    void set_bit(uint64_t bit_index) noexcept {
        const size_t word = static_cast<size_t>((bit_index >> 3) % 7);
        const uint64_t mask = 1ULL << (bit_index & 63);
        bits_[word].fetch_or(mask, std::memory_order_relaxed);
    }

    [[nodiscard]] bool test_bit(uint64_t bit_index) const noexcept {
        const size_t word = static_cast<size_t>((bit_index >> 3) % 7);
        const uint64_t mask = 1ULL << (bit_index & 63);
        return (bits_[word].load(std::memory_order_relaxed) & mask) != 0;
    }

public:
    explicit AdaptiveBloomFilter(uint64_t seed = 0xDEADBEEFCAFEBABEULL) noexcept : seed_(seed) {
        for (auto& word : bits_) {
            word.store(0, std::memory_order_relaxed);
        }
    }

    // İmzayı filtreleye ekle (Kontaminasyon)
    void add(uint64_t signature) noexcept {
        const uint64_t h1 = hash(signature, 0x1111111111111111ULL);
        const uint64_t h2 = hash(signature, 0x2222222222222222ULL);

        // 7 adet 64-bitlik blok var (0-6)
        set_bit(h1);
        set_bit(h2);
    }

    // İmza burada kesinlikle YOK mu? Veya muhtemelen VAR mı?
    [[nodiscard]] bool maybe_contains(uint64_t signature) const noexcept {
        const uint64_t h1 = hash(signature, 0x1111111111111111ULL);
        const uint64_t h2 = hash(signature, 0x2222222222222222ULL);

        return test_bit(h1) && test_bit(h2);
    }

    // Filtreyi temizle
    void clear() noexcept {
        for (auto& word : bits_) {
            word.store(0, std::memory_order_relaxed);
        }
    }
};

} // namespace octulip::security
