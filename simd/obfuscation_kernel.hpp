#pragma once

#include "data_structs.hpp"
#include <hwy/highway.h>
#include <cstring>

namespace octulip::math {

HWY_BEFORE_NAMESPACE();
namespace hwy = hwy::HWY_NAMESPACE;

// --- DÖNÜŞÜM VE GİZLEME ÇEKİRDEĞİ ---

// 1. SOA'dan AoSoA'ya Dönüşüm (CPU -> GPU Gönderimi İçin)
inline void SoAToAoSoA(const Vec3SOA& soa, AoSoA8x3* aosoa, size_t count) noexcept {
    // CappedTag<float, 8>: İşlemcinin AVX-512 desteği olsa bile
    // işi 8 elemanlık (AVX2) bloklar halinde yapmaya zorlar (Taşmayı önler).
    const hwy::CappedTag<float, 8> d;
    const size_t N = Lanes(d); // AVX2 için 8, SSE için 4

    size_t block_idx = 0;
    // Dış döngü 8'erli tam bloklar halinde gezer
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        auto& block = aosoa[block_idx++];

        // Eğer N=8 ise bir kerede, N=4 ise iki kerede bloğu doldurur
        for (size_t j = 0; j < 8; j += N) {
            // LoadU: Hizalanmamış vector belleğinden güvenli okuma
            auto vx = LoadU(d, &soa.x[i + j]);
            auto vy = LoadU(d, &soa.y[i + j]);
            auto vz = LoadU(d, &soa.z[i + j]);

            // Store: AoSoA8x3 alignas(64) olduğu için hizalı yazma
            Store(vx, d, &block.x[j]);
            Store(vy, d, &block.y[j]);
            Store(vz, d, &block.z[j]);
        }
    }
    if (i < count) {
        auto& block = aosoa[block_idx];
        block = AoSoA8x3{};
        for (size_t j = 0; i + j < count; ++j) {
            block.x[j] = soa.x[i + j];
            block.y[j] = soa.y[i + j];
            block.z[j] = soa.z[i + j];
        }
    }
}

// 2. AoSoA'dan SOA'ya Dönüşüm (GPU -> CPU Alımı İçin)
inline void AoSoAToSoA(const AoSoA8x3* aosoa, Vec3SOA& soa, size_t count) noexcept {
    const hwy::CappedTag<float, 8> d;
    const size_t N = Lanes(d);

    size_t block_idx = 0;
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const auto& block = aosoa[block_idx++];

        for (size_t j = 0; j < 8; j += N) {
            // AoSoA'dan hizalı okuma
            auto vx = Load(d, &block.x[j]);
            auto vy = Load(d, &block.y[j]);
            auto vz = Load(d, &block.z[j]);

            // SOA'ya (vector) hizasız yazma
            StoreU(vx, d, &soa.x[i + j]);
            StoreU(vy, d, &soa.y[i + j]);
            StoreU(vz, d, &soa.z[i + j]);
        }
    }
    if (i < count) {
        const auto& block = aosoa[block_idx];
        for (size_t j = 0; i + j < count; ++j) {
            soa.x[i + j] = block.x[j];
            soa.y[i + j] = block.y[j];
            soa.z[i + j] = block.z[j];
        }
    }
}

// 3. Anti-Cheat Faz Kaydırması (Structural Obfuscation)
inline void PhaseShift(AoSoA8x3* blocks, size_t block_count) noexcept {
    for (size_t i = 0; i < block_count; ++i) {
        auto& blk = blocks[i];
        // X ve Z dizilerinin bellek adreslerini takas et
        std::swap(blk.x, blk.z);
    }
}

} // namespace hwy
HWY_AFTER_NAMESPACE();

 // namespace octulip::math
