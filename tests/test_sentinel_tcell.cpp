#include <gtest/gtest.h>
#include "../colony/sentinel_tcell.hpp"

using namespace octulip::colony;

TEST(SentinelTCellTest, NormalScanCycle) {
    SentinelTCell<3> tcell; // 3 lale merkezi olan bir küre

    // Başlangıçta küre yörüngede, T-Akyuvar devriyede
    EXPECT_EQ(tcell.get_sphere_state(), SphereState::Orbiting);
    EXPECT_EQ(tcell.get_tcell_state(), TCellState::Patrolling);

    // 1. Yörüngesel Uzanti: Tüm merkezlere bağlan
    ASSERT_TRUE(tcell.extend_tentacles());
    EXPECT_EQ(tcell.get_tcell_state(), TCellState::Scanning);
    EXPECT_TRUE(tcell.is_tentacles_connected());

    // 2. Kuantum Tarama: Hepsi temiz, devriyeye dön
    tcell.scan_centers();
    EXPECT_EQ(tcell.get_tcell_state(), TCellState::Patrolling);
    EXPECT_FALSE(tcell.is_tentacles_connected());
}

TEST(SentinelTCellTest, PoisonDetectionAndMitosis) {
    SentinelTCell<3> tcell;

    // Dış tehdit 1. merkeze zehir enjekte etti
    tcell.poison_center(1);

    // T-Akyuvar tarama başlattı
    ASSERT_TRUE(tcell.extend_tentacles());
    tcell.scan_centers();

    // Zehir bulundu, Defending moduna geçti
    EXPECT_EQ(tcell.get_tcell_state(), TCellState::Defending);

    // 3. Savunma: Küre izole edildi
    tcell.defend_sphere();
    EXPECT_EQ(tcell.get_sphere_state(), SphereState::Isolated);
    EXPECT_EQ(tcell.get_tcell_state(), TCellState::Patrolling);

    // 4. Mitosis: Temizlenip yörüngeye geri döndü
    tcell.mitosis();
    EXPECT_EQ(tcell.get_sphere_state(), SphereState::Orbiting);
}

TEST(SentinelTCellTest, NoBlindIsolation_Enforced) {
    SentinelTCell<3> tcell;

    // TLA+ Kuralı: Tarama (Scanning) yapılmadan Defending moduna geçilemez
    // Devriye halindeyken direkt savunma çağrısı yaparsak hiçbir şey olmamalı
    tcell.defend_sphere();

    EXPECT_NE(tcell.get_sphere_state(), SphereState::Isolated);
    EXPECT_EQ(tcell.get_sphere_state(), SphereState::Orbiting);
}
