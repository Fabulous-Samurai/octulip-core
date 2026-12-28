#pragma once

#include "include/config.hpp"
#include <cstdint>
#include <array>
#include <bitset>

namespace octulip::colony {

// Hiperküp Boyutu (Örn: 3D = 8 hücre, 4D = 16 hücre, 5D = 32 hücre)
template <size_t Dimensions>
struct HypercubeAddress {
    static_assert(Dimensions > 0 && Dimensions <= 6, "Maksimum 6 boyut (64 hücre) desteklenmektedir.");

    uint8_t address{0};

    constexpr explicit HypercubeAddress(uint8_t addr) noexcept : address(addr) {}
    constexpr HypercubeAddress() noexcept = default;

    // İki hücre arasındaki Hamming mesafesi (Donanımsal popcnt)
    // CPU'da tek döngüde çalışır.
    [[nodiscard]] constexpr uint8_t distance_to(const HypercubeAddress& other) const noexcept {
        // Eğer donanım popcnt desteği varsa compiler bunu 1 cycle'da yapar
        return static_cast<uint8_t>(std::bitset<6>(address ^ other.address).count());
    }

    // Komşu hücreye geçiş (Belirli bir boyutta ileri/geri)
    [[nodiscard]] constexpr HypercubeAddress flip_dimension(size_t dim) const noexcept {
        if (dim >= Dimensions) {
            return *this;
        }
        return HypercubeAddress(static_cast<uint8_t>(address ^ (uint32_t{1} << dim)));
    }

    [[nodiscard]] constexpr bool operator==(const HypercubeAddress& other) const noexcept {
        return address == other.address;
    }
};

// Mikro Hiperküp (Black Ops Mangası)
// Doğrudan L1 Önbelleğe (64 byte) oturur. İz bırakmadan sahte veri basar.
struct alignas(64) MicroHypercube {
    HypercubeAddress<3> address; // 3D = 8 Mangalık bir bölge
    uint8_t payload[56]{};       // Sadece 64 byte toplam! Registıra sığar.
    uint8_t status{0};           // 0: Boş, 1: Aktif Saldırı, 2: İmha Edildi
};

// Mezo Hiperküp (Kolordu)
// L3 önbellek seviyesinde çalışır, birimler arası köprüdür.
struct alignas(64) MezoHypercube {
    HypercubeAddress<4> address; // 4D = 16 Kolordi
    std::array<MicroHypercube, 8> micro_units{};
    uint64_t crc_checksum{0};    // T-Akyuvar bütünlük kontrolü için
};

} // namespace octulip::colony
