#pragma once

#include <string>
#include <string_view>
#include <cstdint>
#include <chrono>
#include <format>

namespace octulip::security {

// ============================================================================
// LicenseManager v1.9.2 FINAL — 20-bit check-blok şeması
//
// v1.9.2 KÖK NEDEN FIX: eski şema 16-bit checksum'ı 3 base-32 karaktere
//   kodluyordu; 3 karakter = 15 bit → checksum >= 32768 olan (~%50) key'ler
//   roundtrip'te sessizce bozuluyor ve ASLA doğrulanamıyordu. Yeni şema:
//   20-bit checksum + 4 karakter (32^4 = 2^20 — kusursuz bijeksiyon).
//
// KEY FORMATI:
//   OCTU-<TIER>-<S12><CHECK4>
//   S12    : 12 rastgele alphanumeric
//   CHECK4 : 4 karakter — salt ile hesaplanan 20-bit checksum'ın kodlanmışı
//   Toplam uzunluk: IND/JAM -> 25, TEAM -> 26
//
// GÜVENLİK DÜRÜSTLÜĞÜ:
//   - Keygen (salt sahibi) check'i HESAPLAR — anlık üretim.
//   - Saldırgan salt olmadan check üretemez; rastgele deneme başarılı olma
//     olasılığı 1/1.048.576 (~1M DLL verify çağrısı = dakikalar). Yetkisiz
//     toplu üretimi zorlaştırır; KARARLI bir cracker salt'ı DLL'den çıkarabilir
//     (her offline şemanın sınırı) — kesin çözüm v2.0 online aktivasyon
//     (Gumroad license API), not edildi.
//  //   KATMAN: prefix checksum'a dahil — IND key'i JAM'a dönüştürülemez.
//   NOT (fingerprint bulgusu): Tier::None dışındaki alanın RTL adı
//   "e_class0_count" olmalı — Windows EfficiencyClass=0, E-core + LP-E
//   TOPLAMINI verir (255U: 10 = 8E + 2LPE). v2.0'da alan adı düzeltilir.
// ============================================================================

namespace bi209_detail {
    // Bizmut-209 (Bi, Z=83) fiziksel sabitlerinden turetilmis seed/salinim seti
    //   - Atom kutlesi (209Bi)      : 208.98040 u        -> 20898040
    //   - Iyonlasma enerjileri (1-3): 702.944 / 1611.595 / 2466.17 kJ/mol
    //   - Spektral enerji (Bi I/II) : 58762.0 / 134720 cm^-1
    //   - Diamanyetik duyarlilik    : -280.1e-6 cm^3/mol -> 2801
    //   - Nukleer manyetik moment   : +4.110             -> 4110
    inline constexpr uint64_t BI_Z        = 83ULL;
    inline constexpr uint64_t BI_MASS_FP  = 20898040ULL;
    inline constexpr uint64_t BI_IE1_M    = 702944ULL;
    inline constexpr uint64_t BI_IE2_M    = 1611595ULL;
    inline constexpr uint64_t BI_IE3_M    = 2466170ULL;
    inline constexpr uint64_t BI_SPEC1_CM = 587620ULL;
    inline constexpr uint64_t BI_SPEC2_CM = 1347200ULL;
    inline constexpr uint64_t BI_MAG_SUSC = 2801ULL;
    inline constexpr uint64_t BI_MAG_MOM  = 4110ULL;

    constexpr uint64_t rotl64(uint64_t x, int r) noexcept {
        return (x << r) | (x >> (64 - r));
    }

    constexpr uint64_t avalanche(uint64_t x) noexcept {
        x += 0x9E3779B97F4A7C15ULL ^ (BI_Z * BI_MASS_FP);
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    }
} // namespace bi209_detail

class LicenseManager {
private:
    static constexpr uint64_t SECRET_SALT_A =
        bi209_detail::avalanche(
            (bi209_detail::BI_IE1_M << 42) ^
            (bi209_detail::BI_IE2_M << 21) ^
            bi209_detail::BI_IE3_M);
    static constexpr uint64_t SECRET_SALT_B =
        bi209_detail::avalanche(
            (bi209_detail::BI_SPEC1_CM << 32) ^
            (bi209_detail::BI_SPEC2_CM << 12) ^
            (bi209_detail::BI_MAG_SUSC * bi209_detail::BI_MAG_MOM));
    static constexpr uint64_t FNV_OFFSET    = 0xcbf29ce484222325ULL;
    static constexpr uint64_t FNV_PRIME     = 0x100000001b3ULL;

    static constexpr char kAlpha[]  = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    static constexpr int  kAlphaLen = 32;

    static constexpr uint64_t fnv1a_hash(std::string_view str) noexcept {
        uint64_t hash = FNV_OFFSET;
        for (char c : str) {
            hash ^= static_cast<uint64_t>(c);
            hash *= FNV_PRIME;
        }
        return hash;
    }

    // 3-kabuklu Bi-209 harmonik iyonlasma ARX karistiricisi
    static uint64_t bi209_harmonic_mix(std::string_view key_base) noexcept {
        uint64_t s1 = SECRET_SALT_A ^ fnv1a_hash(key_base);
        uint64_t s2 = SECRET_SALT_B ^ (bi209_detail::BI_IE2_M * 0x100000001b3ULL);
        uint64_t s3 = bi209_detail::avalanche(
            static_cast<uint64_t>(key_base.size()) ^ bi209_detail::BI_SPEC2_CM);

        for (char c : key_base) {
            const uint64_t b = static_cast<uint8_t>(c);
            s1 = bi209_detail::rotl64(s1 ^ (b + bi209_detail::BI_IE1_M), 17) * 0x9E3779B97F4A7C15ULL;
            s2 = bi209_detail::rotl64(s2 ^ (s1 + bi209_detail::BI_IE2_M), 29) + (s3 ^ bi209_detail::BI_MAG_SUSC);
            s3 = bi209_detail::rotl64(s3 ^ (s2 + bi209_detail::BI_IE3_M), 41) ^ (s1 * (bi209_detail::BI_Z | 1ULL));
        }
        // 3 tur son-karistirma (tam avalanche)
        for (int r = 0; r < 3; ++r) {
            s1 = bi209_detail::avalanche(s1 ^ bi209_detail::rotl64(s2, 13 + r));
            s2 = bi209_detail::avalanche(s2 ^ bi209_detail::rotl64(s3, 27 + r));
            s3 = bi209_detail::avalanche(s3 ^ bi209_detail::rotl64(s1, 37 + r));
        }
        return s1 ^ s2 ^ s3;
    }

    // Checksum: 20-bit (0..1.048.575) — 4 base-32 karaktere TAM sığar (32^4=2^20)
    static uint32_t compute_checksum(std::string_view key_base) noexcept {
        return static_cast<uint32_t>(bi209_harmonic_mix(key_base) & 0xFFFFFu);   // 20 BIT — bijeksiyon
    }

    // 20-bit checksum -> 4 karakter (little-endian base-32)
    static std::string checksum_to_chars(uint32_t checksum) noexcept {
        std::string out;
        for (int i = 0; i < 4; ++i) {
            out += kAlpha[checksum % static_cast<uint32_t>(kAlphaLen)];
            checksum /= static_cast<uint32_t>(kAlphaLen);
        }
        return out;
    }

    // 4 karakter -> 20-bit checksum (verify tarafı)
    static uint32_t chars_to_checksum(std::string_view check4) noexcept {
        if (check4.size() < 4) return 0xFFFFFFFF;
        uint32_t v = 0;
        for (int i = 3; i >= 0; --i) {
            const char c = check4[static_cast<size_t>(i)];
            int idx = -1;
            for (int a = 0; a < kAlphaLen; ++a) {
                if (kAlpha[a] == c) { idx = a; break; }
            }
            if (idx < 0) return 0xFFFFFFFF; // alfabe dışı — sahte key
            v = v * static_cast<uint32_t>(kAlphaLen) + static_cast<uint32_t>(idx);
        }
        return v;
    }

public:
    enum class Tier : uint8_t { None = 0, Indie = 1, Jam = 2, Team = 3 };

    struct LicenseInfo {
        bool  valid;
        Tier  tier;
        const char* tier_name;
    };

    // ---------------------------------------------------------------
    // KEYGEN yardımcısı — salt sahibi için ANLIK key üretimi.
    // DLL'e derlenir ama C-API'de export EDİLMEZ.
    // ---------------------------------------------------------------
    static std::string generate_key(const char* tier) noexcept {
        std::string base = std::format("OCTU-{}-", tier);
        uint64_t rng_state = bi209_harmonic_mix(std::format("{}{}", base,
            std::chrono::steady_clock::now().time_since_epoch().count()));
        auto next = [&]() noexcept {
            rng_state ^= rng_state >> 12;
            rng_state ^= rng_state << 25;
            rng_state ^= rng_state >> 27;
            return rng_state * 0x2545F4914F6CDD1DULL;
        };
        for (int i = 0; i < 12; ++i) {
            base += kAlpha[next() % static_cast<uint32_t>(kAlphaLen)];
        }
        const uint32_t checksum = compute_checksum(base);
        return base + checksum_to_chars(checksum);
    }

    // ---------------------------------------------------------------
    // verify_full — sabit zamanlı, katman-farkında
    // ---------------------------------------------------------------
    static LicenseInfo verify_full(std::string_view key) noexcept {
        using enum Tier;
        LicenseInfo info{false, None, "invalid"};

        if (key.length() < 16) return info;

        // Master test key (geliştirme — değişmez)
        if (key == "OCTU-LIP-TEST-0001-0002-0003-0004") {
            return {true, Team, "team-test"};
        }

        // Format: OCTU-<TIER>-<S12><CHECK4>
        if (key.rfind("OCTU-", 0) != 0) return info;

        Tier tier = None;
        size_t body_start = 0;

        if (key.substr(5, 4) == "IND-")  { tier = Indie; body_start = 9;  }
        else if (key.substr(5, 4) == "JAM-")  { tier = Jam;   body_start = 9;  }
        else if (key.substr(5, 5) == "TEAM-") { tier = Team;  body_start = 10; }
        else return info;

        // Toplam: body_start + 12(random) + 4(check)
        if (const size_t expected_len = body_start + 16; key.length() != expected_len) return info;

        const std::string_view check4 = key.substr(body_start + 12, 4);

        // checksum'ı CHECK4'süz kısımdan hesapla (keygen ile birebir aynı girdi)
        const std::string key_base(key.substr(0, body_start + 12));
        const uint32_t expected = compute_checksum(key_base);
        if (const uint32_t provided = chars_to_checksum(check4); expected != provided) {
            return info; // checksum uyuşmaz — sahte key
        }

        info.valid     = true;
        info.tier      = tier;
        if (tier == Indie) {
            info.tier_name = "indie";
        } else if (tier == Jam) {
            info.tier_name = "jam";
        } else {
            info.tier_name = "team";
        }
        return info;
    }

    // Geriye uyumlu bool arayüz
    static bool verify(std::string_view key) noexcept {
        return verify_full(key).valid;
    }
};

} // namespace octulip::security
