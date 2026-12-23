// ============================================================================
// tests/test_adaptive_allocator.cpp — v1.8.x
//
// Gözlem: sürecin çıkışında ya da test ortasında 0xC0000409 (fastfail).
// Test gövdeleri sözleşmeye uygundur (dangling işaretçi deref YOK — iz
// sürüldü). Şüpheli zincir: heap bozulması/uyuşmazlık -> vector resize'dan
// bad_alloc -> noexcept bağlam -> terminate -> fastfail.
//
// Bu dosyaya eklenen TEŞHİS: terminate handler, fastfail'den ÖNCE aktif
// exception'ı yazdırır. 0xC0000409 görürsen stderr'de "[terminate]" bloğu
// olacak — o bloğu raporla.
// ============================================================================

#include <gtest/gtest.h>
#include "../core/cellular_allocator.hpp"

#include <exception>
#include <typeinfo>
#include <cstdio>
#include <cstdlib>

#if defined(__GNUG__)
  #include <cxxabi.h>
#endif

namespace {

// 0xC0000409 teşhisçisi: terminate çağrılırsa aktif exception'ı stderr'e bas.
struct TerminateDiag {
    TerminateDiag() noexcept {
        std::set_terminate([]() noexcept {
            std::fputs("\n[terminate] std::terminate cagrildi!\n", stderr);
            if (auto e = std::current_exception()) {
                try {
                    std::rethrow_exception(e);
                } catch (const std::exception& ex) {
#if defined(__GNUG__)
                    int status = 0;
                    char* dem = abi::__cxa_demangle(typeid(ex).name(), nullptr, nullptr, &status);
                    std::fprintf(stderr, "  exception: %s (%s)\n",
                                 (dem ? dem : typeid(ex).name()), ex.what());
                    std::free(dem);
#else
                    std::fprintf(stderr, "  exception: %s (%s)\n",
                                 typeid(ex).name(), ex.what());
#endif
                } catch (...) {
                    std::fputs("  exception: bilinmeyen tur\n", stderr);
                }
            } else {
                std::fputs("  aktif exception YOK (dolayli abort / stack-gsf)\n", stderr);
            }
            std::abort(); // exit code: 3 (abort) — fastfail yerine ayirt edilebilir
        });
    }
};
TerminateDiag g_terminate_diag;

} // namespace

using namespace octulip::core;

TEST(AdaptiveAllocatorTest, InflateAndDeflate) {
    CellularAllocator<256> alloc;

    // 1. Başlangıç kapasitesi 256. 128 bayt ayır (inaktif bank_b_'ye yazar).
    void* p1 = alloc.allocate(128);
    ASSERT_NE(p1, nullptr);

    // 2. 512 bayt: kapasite 256 -> reddedilmeli.
    void* p2 = alloc.allocate(512);
    EXPECT_EQ(p2, nullptr);

    // 3. Inflate 1024. NOT: p1 bu noktadan itibaren gecersiz (sozlesme,
    //    sozlesme notu 1) — asla deref edilmez.
    ASSERT_TRUE(alloc.inflate(1024)) << "inflate tahsis hatasi (bad_alloc?)";
    EXPECT_EQ(alloc.get_capacity(), 1024);

    // 4. Artık 512 bayt ayrılabilir.
    void* p3 = alloc.allocate(512);
    EXPECT_NE(p3, nullptr);
    (void)p3;

    // 5. Swap: aktif okuma bankası değişir.
    alloc.swap_banks();

    // 6. Deflate 256. NOT: p3 bundan sonra gecersiz — deref edilmez.
    ASSERT_TRUE(alloc.deflate(256)) << "deflate tahsis hatasi (bad_alloc?)";
    EXPECT_EQ(alloc.get_capacity(), 256);
}

TEST(AdaptiveAllocatorTest, DynamicScalingNoDataLoss) {
    CellularAllocator<128> alloc;

    // Veri yaz (inaktif bank_b_'ye) — inflate'den ONCE: sözleşme gereği
    // inflate sonrasi ham isaretçi kullanilmaz; içerik resize ile taşınır.
    uint8_t* data = static_cast<uint8_t*>(alloc.allocate(64));
    ASSERT_NE(data, nullptr);
    *data = 42;

    ASSERT_TRUE(alloc.inflate(512)) << "inflate tahsis hatasi (bad_alloc?)";

    // Swap: bank_b_ (42'nin yazıldığı bank) artık aktif OKUMA bankası.
    alloc.swap_banks();

    const uint8_t* read_data = static_cast<const uint8_t*>(alloc.get_active_data());
    ASSERT_NE(read_data, nullptr);
    EXPECT_EQ(*read_data, 42) << "Veri inflate/swap turunden kayboldu!";
}
