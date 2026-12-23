#include <gtest/gtest.h>
#include "../colony/hypercube_topology.hpp"

using namespace octulip::colony;

TEST(HypercubeTest, AddressDistance) {
    HypercubeAddress<3> addr1(0b000); // 0
    HypercubeAddress<3> addr2(0b111); // 7

    // 000 ve 111 arasındaki Hamming mesafesi 3'tür (3 bit farklı)
    EXPECT_EQ(addr1.distance_to(addr2), 3);

    HypercubeAddress<3> addr3(0b101);
    // 000 ve 101 arasındaki mesafe 2'dir
    EXPECT_EQ(addr1.distance_to(addr3), 2);
}

TEST(HypercubeTest, DimensionFlip) {
    HypercubeAddress<3> addr(0b000);

    // 0. boyutu çevir (X ekseni)
    auto addr_x = addr.flip_dimension(0);
    EXPECT_EQ(addr_x.address, 0b001);

    // 2. boyutu çevir (Z ekseni)
    auto addr_z = addr.flip_dimension(2);
    EXPECT_EQ(addr_z.address, 0b100);
}

TEST(HypercubeTest, MicroHypercubeAlignment) {
    MicroHypercube cube;

    // 64-bayt hizalı olduğundan emin ol (L1 cache satırı)
    uintptr_t addr = reinterpret_cast<uintptr_t>(&cube);
    EXPECT_EQ(addr % 64, 0);

    // Boyut kontrolü (L1 cache satırını aşmamalı)
    EXPECT_LE(sizeof(MicroHypercube), 64);
}
