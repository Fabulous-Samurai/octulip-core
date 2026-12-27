#include <gtest/gtest.h>
#include "../core/cellular_allocator.hpp"
#include <cstring>

using namespace octulip::core;

TEST(CellularAllocatorTest, PingPongSwap) {
    // 2 adet 256 baytlık küre (Bank)
    CellularAllocator<256> allocator;

    // 1. Döngü: Aktif Bank A'dır (Üretici B'ye yazar, Tüketici A'dan okur)
    // Başlangıçta A aktif olduğu için B'ye yazmalıyız.
    uint8_t* data1 = static_cast<uint8_t*>(allocator.allocate(64));
    ASSERT_NE(data1, nullptr);
    *data1 = 100; // Veriyi yaz

    // Swap (Ping-Pong) yapıyoruz. Artık B aktif, A pasif (Yeni üretim A'ya yapılacak)
    allocator.swap_banks();

    // 2. Döngü: Aktif Bank B'dir.
    // Şimdi allocate dersek, A'ya yazmalıyız.
    uint8_t* data2 = static_cast<uint8_t*>(allocator.allocate(64));
    ASSERT_NE(data2, nullptr);
    *data2 = 200; // Yeni veriyi A'ya yaz

    // data1 ve data2 farklı banklarda olmalı!
    // data1 Bank B'de, data2 Bank A'da.
    EXPECT_NE(reinterpret_cast<uintptr_t>(data1), reinterpret_cast<uintptr_t>(data2));

    // Tüketici (Aktif bank) şu an B'yi okumalı ve içinde 100 olmalı
    const uint8_t* active_data = static_cast<const uint8_t*>(allocator.get_active_data());
    EXPECT_EQ(*active_data, 100);

    // Tekrar swap yaparsak A aktif olur ve içinde 200 olmalı
    allocator.swap_banks();
    active_data = static_cast<const uint8_t*>(allocator.get_active_data());
    EXPECT_EQ(*active_data, 200);
}

TEST(CellularAllocatorTest, ZeroFragmentation) {
    CellularAllocator<128> allocator;

    // 64 byte ayır
    void* p1 = allocator.allocate(64);
    ASSERT_NE(p1, nullptr);

    // 64 byte daha ayır (Kapasite 128, 64+64=128 tam sığar)
    void* p2 = allocator.allocate(64);
    ASSERT_NE(p2, nullptr);

    // 1 byte daha ayırmaya çalış (Kapasite aşıldı)
    void* p3 = allocator.allocate(1);
    EXPECT_EQ(p3, nullptr); // Tahsis başarısız olmalı (Hard Limit)

    // Swap yaparsak offset sıfırlanır ve tekrar 128 byte yer vardır
    allocator.swap_banks();
    void* p4 = allocator.allocate(128);
    EXPECT_NE(p4, nullptr); // Başarılı
}

TEST(CellularAllocatorTest, InflateDeflateBothBanks) {
    CellularAllocator<256> allocator;

    // Aktif bank A (yazma hedefi B): <= mevcut ve > mevcut yolları
    EXPECT_TRUE(allocator.inflate(128));
    EXPECT_EQ(allocator.get_capacity(), 256);
    EXPECT_TRUE(allocator.inflate(512));
    EXPECT_EQ(allocator.get_capacity(), 512);

    // deflate: >= mevcut, ==0 ve gerçek küçültme yolları
    EXPECT_TRUE(allocator.deflate(512));
    EXPECT_TRUE(allocator.deflate(0));
    EXPECT_EQ(allocator.get_capacity(), 512);
    EXPECT_TRUE(allocator.deflate(128));
    EXPECT_EQ(allocator.get_capacity(), 128);

    // Aktif bank B (yazma hedefi A): diğer bankın inflate/deflate yolu
    allocator.swap_banks();
    EXPECT_TRUE(allocator.inflate(512));
    EXPECT_EQ(allocator.get_capacity(), 512);
    EXPECT_TRUE(allocator.deflate(64));
    EXPECT_EQ(allocator.get_capacity(), 64);
}

TEST(CellularAllocatorTest, AllocateOverflowSecondBank) {
    CellularAllocator<128> allocator;

    ASSERT_NE(allocator.allocate(64), nullptr); // B bankası
    allocator.swap_banks();                     // A bankası yazma hedefi
    ASSERT_NE(allocator.allocate(128), nullptr);
    EXPECT_EQ(allocator.allocate(1), nullptr);  // A bankası taşma sınırı
}

TEST(CellularAllocatorTest, SwapClearFlagsBothBanks) {
    CellularAllocator<64> allocator;

    auto* p = static_cast<uint8_t*>(allocator.allocate(16));
    ASSERT_NE(p, nullptr);
    *p = 42;

    allocator.swap_banks(false); // aktif A: clear=false
    EXPECT_EQ(static_cast<const uint8_t*>(allocator.get_active_data())[0], 42);

    auto* q = static_cast<uint8_t*>(allocator.allocate(16));
    ASSERT_NE(q, nullptr);
    *q = 99;

    allocator.swap_banks(false); // aktif B: clear=false
    EXPECT_EQ(static_cast<const uint8_t*>(allocator.get_active_data())[0], 99);
}
