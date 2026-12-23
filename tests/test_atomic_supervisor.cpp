#include <gtest/gtest.h>
#include "../colony/atomic_supervisor.hpp"
#include <thread>
#include <vector>

using namespace octulip::colony;

TEST(AtomicSupervisorTest, PoisonAndIsolate) {
    AtomicColonySupervisor supervisor(8);

    // Başlangıçta tüm hücreler sağlıklı ve bağlı
    EXPECT_EQ(supervisor.get_state(0), AtomState::Healthy);
    EXPECT_TRUE(supervisor.is_bond_active(0));
    EXPECT_FALSE(supervisor.is_decoy_active(0));

    // Saldırı geldi! (T-Akyuvar tespit etti)
    supervisor.poison_and_isolate(0);

    // Hücre anında izole edildi ve bağlar kesildi
    EXPECT_EQ(supervisor.get_state(0), AtomState::Isolated);
    EXPECT_FALSE(supervisor.is_bond_active(0)); // İletişım kapandı

    // Honeypot (Sahte veri) devrede
    EXPECT_TRUE(supervisor.is_decoy_active(0));
}

TEST(AtomicSupervisorTest, MitosisHeals) {
    AtomicColonySupervisor supervisor(8);

    // Önce hücreyi zehirle
    supervisor.poison_and_isolate(1);
    ASSERT_EQ(supervisor.get_state(1), AtomState::Isolated);

    // Diriltme işlemi (Mitosis)
    supervisor.mitosis(1);

    // Sistem tamamen eski sağlıklı haline döndü
    EXPECT_EQ(supervisor.get_state(1), AtomState::Healthy);
    EXPECT_TRUE(supervisor.is_bond_active(1)); // Bağlar yeniden açıldı
    EXPECT_FALSE(supervisor.is_decoy_active(1)); // Honeypot kapandı
}

TEST(AtomicSupervisorTest, ConcurrentPoisoning) {
    AtomicColonySupervisor supervisor(1000);
    std::vector<std::thread> threads;

    // 50 thread aynı anda 0. indekse saldırsın (Yarış durumu testi)
    for (int i = 0; i < 50; ++i) {
        threads.emplace_back([&]() {
            supervisor.poison_and_isolate(0);
        });
    }

    for (auto& t : threads) t.join();

    // CAS (Compare-And-Swap) sayesinde sadece 1 kez isolate edilmeli, çökme olmamalı
    EXPECT_EQ(supervisor.get_state(0), AtomState::Isolated);
}
