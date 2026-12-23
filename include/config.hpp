#pragma once

#include <cstddef>
#include <cstdint>
#include <atomic>

#if defined(_MSC_VER)
    #include <intrin.h>
#endif

namespace octulip::core {

// L1/L2 önbellek satır hizalaması (False-sharing önleme)
inline constexpr size_t CACHE_LINE_SIZE = 64;

// 16 KB UMA-Uyumlu sayfa boyutu
inline constexpr size_t BANK_PAGE_SIZE = 16384;

// 8 lale havuzu
inline constexpr size_t POOL_COUNT = 8;

// V1.1.0 Aşama 5: Dinamik TMA için bir havuzun maksimum genişleme sınırı
inline constexpr size_t MAX_BANK_COUNT = 1024;

// Geri uyumluluk için (backend/memory_os.hpp bunu kullanıyor)
inline constexpr size_t PETALS_PER_POOL = 3;
inline constexpr size_t TOTAL_BANK_COUNT = POOL_COUNT * PETALS_PER_POOL;
inline constexpr size_t TOTAL_POOL_BYTES = TOTAL_BANK_COUNT * BANK_PAGE_SIZE;


// Derleyici sinyal bariyeri
inline void memory_signal_fence() noexcept {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" ::: "memory");
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

// Lossless mod için işlemci dostu mikro duraklatma (PAUSE / YIELD)
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    #if defined(__GNUC__) || defined(__clang__)
        asm volatile("pause" ::: "memory");
    #elif defined(_MSC_VER)
        _mm_pause();
    #endif
#elif defined(__aarch64__) || defined(_M_ARM64)
    #if defined(__GNUC__) || defined(__clang__)
        asm volatile("yield" ::: "memory");
    #elif defined(_MSC_VER)
        __yield();
    #endif
#else
    memory_signal_fence();
#endif
}

} // namespace octulip::core
