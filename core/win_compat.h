#pragma once
// ============================================================================
// core/win_compat.h — v1.8.0 Windows SDK <-> clang/GCC intrinsic uyum katmani
//
// SORUN: <windows.h> -> winnt.h, _mm_prefetch'i kendi imzasiyla deklare
// eder; clang'in <xmmintrin.h>'i ise void(const void*, int) imzali inline
// fonksiyon tanimlar. Iki imza ayni TU'da bulusursa:
//     error: conflicting types for '_mm_prefetch'
// Include sirasi TU'dan TU'ya degistigi icin BIRCOK dosyada patlar.
// (_xgetbv cakismasiyla ayni aile.)
//
// COZUM: SSE intrinsic'lerini windows.h'ten ONCE yukle (clang tanimi kanonik
// olur); windows.h sonrasi winnt.h'in _mm_prefetch makrosu kalirsa sil.
//
// KALICI ORTAM COZUMU: MSYS2'de `pacman -Syu` — mingw-w64 header'larinin
// clang guard'li surumu bu cakisma ailesini tamamen kapatir.
// ============================================================================

#if defined(_WIN32)

  #if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    #include <xmmintrin.h>   // SSE: clang'in _mm_prefetch inline'i BURADA tanimlanir
    #include <emmintrin.h>   // SSE2
  #endif

  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>

  // winnt.h'in _mm_prefetch makrosu (MSVC SDK: PrefetchCacheLine'a yonlendirir)
  // sonraki intrinsic cagrilarini tip-guvensiz yapar; kaldir. Fonksiyon
  // deklarasyonu ise (eski mingw) bu #ifdef tetiklenmez — zararsiz.
  #ifdef _mm_prefetch
    #undef _mm_prefetch
  #endif

#endif // _WIN32
