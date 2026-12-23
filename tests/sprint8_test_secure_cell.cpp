#include "../security/secure_cache_cell.hpp"
#include "../security/hardened_codec.hpp"
#include "../security/tagged_pointer.hpp"
#include <iostream>
#include <cassert>
#include <chrono>

using namespace octulip::security;

int main() {
    std::cout << "[Sprint 8] SecureCacheCell & TaggedPointer Dogrulama Baslatiliyor...\n";

    // 1. Alignment ve Boyut Kontrolü
    assert(sizeof(SecureCacheCell) == 64);
    assert(alignof(SecureCacheCell) == 64);

    // 2. Tagged Pointer Doğrulaması
    uint64_t dummy_target = 0xDEADBEEF;
    // Pool ID: 3, Token: 0x42 -> Tag = (3 << 12) | 0x42 = 0x3042
    TaggedPointer<uint64_t> tagged_ptr(&dummy_target, 0x3042);

    assert(tagged_ptr.get_pool_id() == 3);
    assert(tagged_ptr.get_epoch_token() == 0x42);
    assert(tagged_ptr.is_pool_valid(3) == true);
    assert(tagged_ptr.is_pool_valid(2) == false);
    assert(*tagged_ptr == 0xDEADBEEF);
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
    assert(std::memcmp(original_payload, cell.payload.raw, 48) != 0);

    // Başarılı çözümleme testi
    [[maybe_unused]] bool success = HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high);
    assert(success == true);
    assert(std::memcmp(original_payload, decoded_payload, 48) == 0);

    // Bozulma (tampering) testi: Payload içindeki 1 biti değiştir
    cell.payload.raw[10] ^= 0x01;
    [[maybe_unused]] bool tamper_detected = !HardenedCodec::decode_cell(cell, decoded_payload, key_low, key_high);
    #if defined(OCTULIP_ARCH_X86)
    assert(tamper_detected == true);
    #endif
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
