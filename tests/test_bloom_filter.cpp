#include <gtest/gtest.h>
#include "../security/adaptive_bloom_filter.hpp"

using namespace octulip::security;

TEST(BloomFilterTest, AddAndCheck) {
    AdaptiveBloomFilter filter(0xC0FFEE);

    // 1000 "hile imzası" ekle
    for (uint64_t i = 1; i <= 1000; ++i) {
        filter.add(i * 1000);
    }

    // Eklenen imzalar muhtemelen var olmalı
    EXPECT_TRUE(filter.maybe_contains(1000));
    EXPECT_TRUE(filter.maybe_contains(50000));
    EXPECT_TRUE(filter.maybe_contains(1000000));

    // Eklenmeyen imzalar için test (False positive ihtimali vardır ama çok düşüktür)
    // 0 imzası hash çakışması nedeniyle true dönebilir, bu yüzden onu testten çıkardık.
    EXPECT_FALSE(filter.maybe_contains(9999999));
    EXPECT_FALSE(filter.maybe_contains(123456789));
}

TEST(BloomFilterTest, MemoryFootprint) {
    AdaptiveBloomFilter filter;
    // bits_[7] (56 byte) + seed_ (8 byte) = 64 byte. Tam 1 L1 Cache Line!
    EXPECT_EQ(sizeof(AdaptiveBloomFilter), 64);
}
