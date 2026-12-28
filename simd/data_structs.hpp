#pragma once

#include "include/config.hpp"
#include <array>
#include <cstddef>

namespace octulip::math {

// Structure of Arrays (SOA) - CPU'nun L1 Önbelleği için mükemmel
// İşaretçileri (pointers) kullanıyoruz ki bu yapıyı doğrudan TMA'nın
// 16KB'lık BankPayload belleğine veya devasa bir GPU buffer'ına map edebilelim.
struct alignas(64) Vec3SOA {
    float* x = nullptr;
    float* y = nullptr;
    float* z = nullptr;
    size_t count = 0;
};

struct alignas(64) Mat4 {
  std::array<float, 16> m{};
};

// Array of Structures of Arrays (AoSoA) - GPU 256-bit+ veri yolları için optimal
// Veriyi 8'lik bloklar halinde paketler. AVX2 (256-bit) tam 8 float işler.
// Bu yapı aynı zamanda "Structural Obfuscation" (Anti-Cheat) için kullanılacak.
struct alignas(64) AoSoA8x3 {
    static constexpr size_t BLOCK_SIZE = 8;
    std::array<float, BLOCK_SIZE> x;
    std::array<float, BLOCK_SIZE> y;
    std::array<float, BLOCK_SIZE> z;
};

} // namespace octulip::math
