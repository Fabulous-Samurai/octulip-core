#include <gtest/gtest.h>

#include "security/hardened_codec.hpp"

#include <array>
#include <cstdint>
#include <cstring>

#if (defined(__x86_64__) || defined(_M_X64)) && defined(__AES__)
#error "test_HardenedCodecFallback must be compiled without __AES__ to cover software fallback paths"
#endif

TEST(HardenedCodecFallback, RoundTripAndFull48ByteTamperRejection) {
    using octulip::security::HardenedCodec;
    using octulip::security::SecureCacheCell;

    const uint64_t kLow{0x0123456789ABCDEFULL};
    const uint64_t kHigh{0xFEDCBA9876543210ULL};
    const uint32_t seq{42u};
    const uint16_t meta{0x1234u};

    std::array<uint8_t, 48> plain{};
    for (std::size_t i{0}; i < plain.size(); ++i) {
        plain[i] = static_cast<uint8_t>((i * 13u + 7u) & 0xFFu);
    }

    SecureCacheCell cell{};
    HardenedCodec::encode_cell(plain.data(), cell, kLow, kHigh, seq, meta);

    // Distinct keystream across 16B blocks: identical plaintext blocks must produce distinct ciphertext.
    std::array<uint8_t, 48> same_blocks{};
    same_blocks.fill(0x42u);
    SecureCacheCell c_same{};
    HardenedCodec::encode_cell(same_blocks.data(), c_same, kLow, kHigh, seq + 1u, meta);
    EXPECT_NE(std::memcmp(c_same.payload.raw.data(), c_same.payload.raw.data() + 16, 16), 0);

    std::array<uint8_t, 48> decoded{};
    ASSERT_TRUE(HardenedCodec::decode_cell(cell, decoded.data(), kLow, kHigh));
    EXPECT_EQ(decoded, plain);

    // Wrong key must reject.
    EXPECT_FALSE(HardenedCodec::decode_cell(cell, decoded.data(), kLow ^ 1ULL, kHigh));
    EXPECT_FALSE(HardenedCodec::decode_cell(cell, decoded.data(), kLow, kHigh ^ 1ULL));

    // Every single byte of the 48-byte payload must be covered by integrity tag.
    for (std::size_t i{0}; i < 48; ++i) {
        SecureCacheCell tampered{cell};
        tampered.payload.raw[i] ^= 0x01u;
        EXPECT_FALSE(HardenedCodec::decode_cell(tampered, decoded.data(), kLow, kHigh))
            << "Tamper undetected at byte " << i;
    }

    // Header tamper must also reject.
    {
        SecureCacheCell bad_seq{cell};
        bad_seq.header.sequence_id ^= 1u;
        EXPECT_FALSE(HardenedCodec::decode_cell(bad_seq, decoded.data(), kLow, kHigh));
    }
    {
        SecureCacheCell bad_meta{cell};
        bad_meta.header.pool_meta ^= 1u;
        EXPECT_FALSE(HardenedCodec::decode_cell(bad_meta, decoded.data(), kLow, kHigh));
    }
}

TEST(HardenedCodecFallback, ConstantTimeMemcmpAndMbaDiffuse) {
    using octulip::security::HardenedCodec;

    const std::array<uint8_t, 8> a{1, 2, 3, 4, 5, 6, 7, 8};
    const std::array<uint8_t, 8> b{1, 2, 3, 4, 5, 6, 7, 8};
    const std::array<uint8_t, 8> c{1, 2, 3, 4, 5, 6, 7, 9};
    const std::array<uint8_t, 4> short_buf{1, 2, 3, 4};

    EXPECT_TRUE(HardenedCodec::constant_time_memcmp(a, b));
    EXPECT_FALSE(HardenedCodec::constant_time_memcmp(a, c));
    EXPECT_FALSE(HardenedCodec::constant_time_memcmp(a, short_buf));

    const uint32_t d1{HardenedCodec::mba_diffuse(0x12345678u, 0x9ABCDEF0u)};
    const uint32_t d2{HardenedCodec::mba_diffuse(0x12345678u, 0x9ABCDEF0u)};
    const uint32_t d3{HardenedCodec::mba_diffuse(0x12345679u, 0x9ABCDEF0u)};
    EXPECT_EQ(d1, d2);
    EXPECT_NE(d1, d3);
}
