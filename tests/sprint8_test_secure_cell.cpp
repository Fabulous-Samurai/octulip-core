#include "../security/secure_cache_cell.hpp"
#include "../security/hardened_codec.hpp"
#include "../security/tagged_pointer.hpp"
#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>

#define OCTULIP_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        std::exit(1); \
    } \
} while (0)

using namespace octulip::security;

int main() {
    std::cout << "[Sprint 8] SecureCacheCell & TaggedPointer Dogrulama Baslatiliyor...\n";

    // 1. Alignment ve Boyut Kontrolü
    OCTULIP_CHECK(sizeof(SecureCacheCell) == 64);
    OCTULIP_CHECK(alignof(SecureCacheCell) == 64);

    // 2. Tagged Pointer Doğrulaması
    uint64_t dummy_target = 0xDEADBEEF;
    // Pool ID: 3, Token: 0x42 -> Tag = (3 << 12) | 0x42 = 0x3042
    TaggedPointer<uint64_t> tagged_ptr(&dummy_target, 0x3042);

    OCTULIP_CHECK(tagged_ptr.get_pool_id() == 3);
    OCTULIP_CHECK(tagged_ptr.get_epoch_token() == 0x42);
    OCTULIP_CHECK(tagged_ptr.is_pool_valid(3) == true);
    OCTULIP_CHECK(tagged_ptr.is_pool_valid(2) == false);
    OCTULIP_CHECK(*tagged_ptr == 0xDEADBEEF);
    std::cout << "  -> TaggedPointer (48-bit address + 16-bit metadata): BASARILI\n";

    // 3. Hardened Codec Encode/Decode Kontrolü
    alignas(64) SecureCacheCell cell;
    uint8_t original_payload[48];
    uint8_t decoded_payload[48];

    for (int i = 0; i < 48; ++i) {
        original_payload[i] = static_cast<uint8_t>(i * 3 + 7);
    }

    const uint64_t key_low = 0x0123456789ABCDEF;
    const uint64_t key_high = 0xFEDCBA9876543210;

    HardenedCodec::encode_cell(original_payload, cell, key_low, key_high, 1001, (3 << 12) | 1);

    // Doğrulama: Şifrelenmiş veri orijinalinden farklı olmalı
    OCTULIP_CHECK(std::memcmp(original_payload, cell.payload.raw.data(), 48) != 0);

    // Başarılı çözümleme testi
    [[maybe_unused]] bool success = HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high);
    OCTULIP_CHECK(success == true);
    OCTULIP_CHECK(std::memcmp(original_payload, decoded_payload, 48) == 0);

    // Bozulma (tampering) testi: Payload içindeki 1 biti değiştir
    cell.payload.raw[10] ^= 0x01;
    [[maybe_unused]] bool tamper_detected = !HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high);
    OCTULIP_CHECK(tamper_detected == true);
    cell.payload.raw[10] ^= 0x01; // restore

    // Her 48 payload baytı ve header alanı tam kapsam doğrulaması
    for (size_t off = 0; off < 48; ++off) {
        cell.payload.raw[off] ^= 0x01;
        OCTULIP_CHECK(!HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high));
        cell.payload.raw[off] ^= 0x01;
    }
    cell.header.pool_meta ^= 0x01;
    OCTULIP_CHECK(!HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high));
    cell.header.pool_meta ^= 0x01;
    cell.header.flags ^= 0x02;
    OCTULIP_CHECK(!HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high));
    cell.header.flags ^= 0x02;

    // Blok-başı benzersiz keystream: özdeş 16B plaintext blokları farklı ciphertext üretmeli
    alignas(64) SecureCacheCell repeat_cell{};
    repeat_cell.header.flags = 0x04; // caller flag bit korunmalı
    uint8_t same_plain[48];
    std::memset(same_plain, 0x42, sizeof(same_plain));
    HardenedCodec::encode_cell(same_plain, repeat_cell, key_low, key_high, 2026, 7);
    OCTULIP_CHECK((repeat_cell.header.flags & 0x05u) == 0x05u);
    OCTULIP_CHECK(std::memcmp(repeat_cell.payload.raw.data(), repeat_cell.payload.raw.data() + 16, 16) != 0);
    OCTULIP_CHECK(std::memcmp(repeat_cell.payload.raw.data() + 16, repeat_cell.payload.raw.data() + 32, 16) != 0);
    OCTULIP_CHECK(std::memcmp(repeat_cell.payload.raw.data(), repeat_cell.payload.raw.data() + 32, 16) != 0);
    OCTULIP_CHECK(HardenedCodec::decode_cell(repeat_cell, decoded_payload, key_low, key_high));
    OCTULIP_CHECK(std::memcmp(same_plain, decoded_payload, 48) == 0);
    std::cout << "  -> Constant-Time HardenedCodec & Tamper Detection: BASARILI\n";

    // 4. Mikro Hız Testi (1 Milyon Hücre Dönüşümü)
    constexpr size_t ITERATIONS = 1'000'000;
    auto start = std::chrono::high_resolution_clock::now();
    for (size_t i = 0; i < ITERATIONS; ++i) {
        HardenedCodec::encode_cell(original_payload, cell, key_low, key_high, static_cast<uint32_t>(i), 0);
    }
    auto end = std::chrono::high_resolution_clock::now();
    double ns_per_cell = std::chrono::duration<double, std::nano>(end - start).count() / ITERATIONS;

    std::cout << "  -> Hucre Basina Islem Suresi: " << ns_per_cell << " ns\n";
    std::cout << "[Sprint 8] Tum Kriterler Kusursuz Dogrulandi!\n";
    return 0;
}
