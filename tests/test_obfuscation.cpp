#include <gtest/gtest.h>
#include "../simd/data_structs.hpp"
#include "../simd/obfuscation_kernel.hpp"
#include <vector>
#include <cmath>

using namespace octulip::math;

TEST(ObfuscationTest, SoAToAoSoA_Transformation) {
    constexpr size_t COUNT = 8; // 1 Blok (AVX2 256-bit = 8 float)
    std::vector<float> x = {1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<float> y = {10, 20, 30, 40, 50, 60, 70, 80};
    std::vector<float> z = {100, 200, 300, 400, 500, 600, 700, 800};

    Vec3SOA soa{x.data(), y.data(), z.data(), COUNT};
    std::vector<AoSoA8x3> aosoa(1);

    SoAToAoSoA(soa, aosoa.data(), COUNT);

    // AoSoA bloğunun içini kontrol et
    EXPECT_FLOAT_EQ(aosoa[0].x[0], 1.0f);
    EXPECT_FLOAT_EQ(aosoa[0].y[0], 10.0f);
    EXPECT_FLOAT_EQ(aosoa[0].z[0], 100.0f);

    EXPECT_FLOAT_EQ(aosoa[0].x[7], 8.0f);
    EXPECT_FLOAT_EQ(aosoa[0].y[7], 80.0f);
    EXPECT_FLOAT_EQ(aosoa[0].z[7], 800.0f);
}

TEST(ObfuscationTest, AoSoAToSoA_Transformation) {
    constexpr size_t COUNT = 8;
    std::vector<float> x = {1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<float> y = {10, 20, 30, 40, 50, 60, 70, 80};
    std::vector<float> z = {100, 200, 300, 400, 500, 600, 700, 800};

    Vec3SOA soa_in{x.data(), y.data(), z.data(), COUNT};
    std::vector<AoSoA8x3> aosoa(1);

    // Önce SOA'dan AoSoA'ya çevir
    SoAToAoSoA(soa_in, aosoa.data(), COUNT);

    // Şimdi AoSoA'dan tekrar SOA'ya çevir (Geri dönüşüm testi)
    std::vector<float> out_x(COUNT), out_y(COUNT), out_z(COUNT);
    Vec3SOA soa_out{out_x.data(), out_y.data(), out_z.data(), COUNT};
    AoSoAToSoA(aosoa.data(), soa_out, COUNT);

    // Verinin bozulmadan geri geldiğini kontrol et
    for (size_t i = 0; i < COUNT; ++i) {
        EXPECT_FLOAT_EQ(soa_out.x[i], x[i]);
        EXPECT_FLOAT_EQ(soa_out.y[i], y[i]);
        EXPECT_FLOAT_EQ(soa_out.z[i], z[i]);
    }
}

TEST(ObfuscationTest, AntiCheat_PhaseShift) {
    constexpr size_t COUNT = 8;
    std::vector<float> x = {1, 1, 1, 1, 1, 1, 1, 1};
    std::vector<float> y = {2, 2, 2, 2, 2, 2, 2, 2};
    std::vector<float> z = {3, 3, 3, 3, 3, 3, 3, 3};

    Vec3SOA soa{x.data(), y.data(), z.data(), COUNT};
    std::vector<AoSoA8x3> aosoa(1);

    // Önce veriyi AoSoA'ya çevir
    SoAToAoSoA(soa, aosoa.data(), COUNT);

    // Hileci geldi! Motor faz kaydırması yapıyor (X ve Z takaslanıyor)
    PhaseShift(aosoa.data(), 1);

    // Artık X dizisinde Z'nin değerleri (3.0f) olmalı (Hileci kandırıldı)
    EXPECT_FLOAT_EQ(aosoa[0].x[0], 3.0f);
    EXPECT_FLOAT_EQ(aosoa[0].z[0], 1.0f);

    // Y dizisi aynı kalmalı
    EXPECT_FLOAT_EQ(aosoa[0].y[0], 2.0f);
}
