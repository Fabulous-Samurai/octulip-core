#pragma once

#include <array>
#include <cstdint>
#include <cstddef>
#include <concepts>
#include <span>

namespace octulip::security {

// Donanımsal 64-Bayt Hizalı Mikro-Hücre
struct alignas(64) SecureCacheCell {
    // 48 Bayt Veri Yükü (HPC, Tensör, ECS veya Ham Akış)
    union {
        std::array<uint8_t, 48>  raw;
        std::array<float, 12>    floats;
        std::array<uint32_t, 12> u32;
        std::array<uint64_t, 6>  u64;
    } payload;

    // 16 Bayt Kriptografik & Protokol Başlığı
    struct {
        uint32_t sequence_id;  // Global TCP benzeri sıra numarası
        uint16_t pool_meta;    // [15:12] Pool ID (0-7), [11:0] Fragment Index
        uint16_t flags;        // Paket bayrakları (SYN, FIN, URG, COMPRESSED vb.)
        std::array<uint8_t, 8> auth_tag;  // 64-bit Kesilmiş AES/GHASH Kimlik Doğrulama Etiketi
    } header;

    // Hücrenin tam olarak 1 önbellek satırı olduğunu garanti altına al
    static constexpr size_t PAYLOAD_SIZE = 48;
    static constexpr size_t HEADER_SIZE  = 16;
    static constexpr size_t TOTAL_SIZE   = 64;
};

static_assert(sizeof(SecureCacheCell) == 64, "SecureCacheCell tam 64 bayt olmalidir!");
static_assert(alignof(SecureCacheCell) == 64, "SecureCacheCell 64-bayt donanim hizalamasina sahip olmalidir!");

} // namespace octulip::security
