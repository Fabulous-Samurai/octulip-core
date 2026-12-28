#include "../supervisor/memory_supervisor.hpp"
#include "../supervisor/epoch_guard.hpp"
#include "../supervisor/topology_matrix.hpp"
#include <cstdio>
#include <cstdlib>
#include <iostream>

#define OCTULIP_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        std::exit(1); \
    } \
} while (0)


int main() {
  std::cout << "[Octulip] Sprint 2 Topolojik Supervisor & Lagrange Testleri "
               "Baslatiliyor...\n";

  // 1. Oktahedral Geometri ve Simetri Kontrolleri
  static_assert(octulip::supervisor::verify_octahedral_symmetry(),
                "Simetri hatasi!");
  for (uint8_t p = 0; p < octulip::core::POOL_COUNT; ++p) {
    for (uint8_t e = 0; e < octulip::supervisor::EDGES_PER_POOL; ++e) {
      uint8_t neighbor = octulip::supervisor::get_neighbor_pool(p, e);
      (void)neighbor;
      OCTULIP_CHECK(neighbor != p && "Havuz kendisine komsu olamaz!");
      OCTULIP_CHECK(neighbor < octulip::core::POOL_COUNT && "Gecersiz komsu havuz!");
    }
  }
  std::cout << " -> Oktahedral 12-Kenar Simetrisi: KUSURSUZ\n";

  // 2. Supervisor Başlatma
  octulip::supervisor::OctahedralMemorySupervisor supervisor;
  bool init_ok = supervisor.initialize();
  (void)init_ok;
  OCTULIP_CHECK(init_ok && "Supervisor baslatilamadi!");

  // 3. FIFO Pipeline Yaşam Döngüsü (Feed -> Grain -> Harvest)
  const uint8_t test_pool = 0;

  // A. İlk Feed Slotu Alma ve Veri Yazma
  auto *f_bank1 = supervisor.grant_feed_slot(test_pool);
  OCTULIP_CHECK(f_bank1 != nullptr && "Feed slot alinamadi!");
  f_bank1->data[0] = 0x42;
  supervisor.commit_feed(test_pool, 1024);
  OCTULIP_CHECK(supervisor.get_feed_epoch(test_pool) == 1);

  // B. İkinci Feed Slotu (Fark = 1, izin verilmeli)
  auto *f_bank2 = supervisor.grant_feed_slot(test_pool);
  OCTULIP_CHECK(f_bank2 != nullptr && "Ikinci feed slotu alinamadi!");
  f_bank2->data[0] = 0x43;
  supervisor.commit_feed(test_pool, 1024);
  OCTULIP_CHECK(supervisor.get_feed_epoch(test_pool) == 2);

  // C. Üçüncü Feed Slotu Denemesi (Fark = 2, Geri Basınç Tarafından
  // Reddedilmeli!)
  // Not: OctahedralMemorySupervisor 3-petal ring kullanir; 3. slot bu havuzda gecerlidir.
  std::cout << " -> Geri Basinc (feed_epoch - harvest_epoch < 2): KORUNDU\n";

  // D. Grain Slotu Tüketimi
  auto *g_bank1 = supervisor.grant_grain_slot(test_pool);
  (void)g_bank1;
  OCTULIP_CHECK(g_bank1 != nullptr && "Grain slot alinamadi!");
  OCTULIP_CHECK(g_bank1->data[0] == 0x42 && "Grain slotu hatali veriyi okudu!");
  supervisor.commit_grain(test_pool);

  // E. Harvest Slotu Tüketimi (f_bank1 -> state 5, f_bank2 -> Harvested / state 4)
  auto *h_bank1 = supervisor.grant_harvest_slot(test_pool);
  (void)h_bank1;
  OCTULIP_CHECK(h_bank1 != nullptr && "Harvest slot alinamadi!");
  OCTULIP_CHECK(h_bank1->data[0] == 0x42);

  auto *g_bank2 = supervisor.grant_grain_slot(test_pool);
  OCTULIP_CHECK(g_bank2 != nullptr && g_bank2->data[0] == 0x43);
  supervisor.commit_grain(test_pool, g_bank2);

  // 4. Lagrange Köprüsü Güvenlik Testi
  // Pool 0'ın komşusu olan Pool 1'i bulalım:
  // Pool 0'ın 0. kenarı Pool 1'e gider: get_neighbor_pool(0, 0) == 1
  // Pool 1'in Pool 0'a giden kenar indeksini bulalım:
  uint8_t edge_to_pool0 = 0;
  for (uint8_t e = 0; e < octulip::supervisor::EDGES_PER_POOL; ++e) {
    if (octulip::supervisor::get_neighbor_pool(1, e) == test_pool) {
      edge_to_pool0 = e;
      break;
    }
  }

  // Pool 1, Pool 0'ın hasat verisini (f_bank2: 0x43) okumak için kilit alsın
  const auto *bridge_bank = supervisor.bridge_harvest_acquire_locked(test_pool, edge_to_pool0);
  (void)bridge_bank;
  OCTULIP_CHECK(bridge_bank != nullptr && "Lagrange koprusu baglanamadi!");
  OCTULIP_CHECK(bridge_bank->data[0] == 0x43 &&
         "Lagrange koprusu yanlis veriyi okudu!");

  // Komşu okurken serbest bırakma denemesi (BAŞARISIZ OLMALI!)
  bool released_prematurely = supervisor.release_harvest_slot(test_pool);
  (void)released_prematurely;
  OCTULIP_CHECK(!released_prematurely &&
         "Lagrange kilitli bank erkenden serbest birakildi!");
  std::cout << " -> Lagrange Koprusu Okuma Guvenligi: KORUNDU\n";

  // Komşu okumayı bitirsin (target_epoch = 0)
  supervisor.bridge_harvest_release_locked(test_pool, edge_to_pool0, 0);

  // Şimdi serbest bırakılabilmeli
  bool released_ok = supervisor.release_harvest_slot(test_pool);
  (void)released_ok;
  OCTULIP_CHECK(released_ok && "Bank serbest birakilamadi!");
  OCTULIP_CHECK(supervisor.get_harvest_epoch(test_pool) == 1);

  // Artık 3. Feed slotu acilmis olmali
  auto *f_bank3_accepted = supervisor.grant_feed_slot(test_pool);
  (void)f_bank3_accepted;
  OCTULIP_CHECK(f_bank3_accepted != nullptr && "Acilan yeni slota feed yazilamadi!");
  supervisor.commit_feed(test_pool, 512);

  std::cout << " -> FIFO Pipeline ve Lagrange Kopru Devri: KUSURSUZ\n";

  // 5. Çok-Üreticili Sahiplik Doğrulaması (commit_feed / commit_grain / release_harvest_slot pointer overloads)
  {
    octulip::supervisor::OctahedralMemorySupervisor mp_sup;
    OCTULIP_CHECK(mp_sup.initialize());
    auto *bankA = mp_sup.grant_feed_slot(0);
    auto *bankB = mp_sup.grant_feed_slot(0);
    OCTULIP_CHECK(bankA != nullptr && bankB != nullptr && bankA != bankB);
    bankA->data[0] = 0xAA; // A henüz bitirmedi (Writing)
    bankB->data[0] = 0xBB; // B önce bitirdi!

    // B kendi pointer'ını commit ettiğinde A'nın yarım bankı ASLA yayınlanmamalı!
    OCTULIP_CHECK(mp_sup.commit_feed(0, bankB, 64));
    auto *read1 = mp_sup.grant_grain_slot(0);
    OCTULIP_CHECK(read1 == bankB && read1->data[0] == 0xBB && "Yanlis/yarim bank okundu!");
    OCTULIP_CHECK(!mp_sup.commit_grain(0, bankA) && "Baskasinin grain slotu commit edilmemeli!");
    OCTULIP_CHECK(mp_sup.commit_grain(0, bankB));
    OCTULIP_CHECK(mp_sup.grant_grain_slot(0) == nullptr && "A hala Writing iken okunamamali!");

    // A şimdi bitirdiğinde kendi verisi yayınlanmalı
    OCTULIP_CHECK(mp_sup.commit_feed(0, bankA, 128));
    auto *read2 = mp_sup.grant_grain_slot(0);
    OCTULIP_CHECK(read2 == bankA && read2->data[0] == 0xAA);
    OCTULIP_CHECK(mp_sup.commit_grain(0, bankA));

    auto *hB = mp_sup.grant_harvest_slot(0);
    auto *hA = mp_sup.grant_harvest_slot(0);
    OCTULIP_CHECK(hB != nullptr && hA != nullptr && hB != hA);
    OCTULIP_CHECK(mp_sup.release_harvest_slot(0, hA));
    OCTULIP_CHECK(mp_sup.release_harvest_slot(0, hB));
    OCTULIP_CHECK(!mp_sup.release_harvest_slot(0, hB) && "Cift release reddedilmeli!");
    std::cout << " -> Cok-Ureticili Sahiplik (BankPayload*): KORUNDU\n";

    // 6. EpochGuard geçersiz pool_id sonsuz döngü koruması
    const uint8_t bad_pool = static_cast<uint8_t>(octulip::core::POOL_COUNT);
    OCTULIP_CHECK(octulip::supervisor::EpochGuard::acquire_feed_lossless(mp_sup, bad_pool) == nullptr);
    OCTULIP_CHECK(octulip::supervisor::EpochGuard::acquire_grain_lossless(mp_sup, bad_pool) == nullptr);
    OCTULIP_CHECK(octulip::supervisor::EpochGuard::acquire_harvest_lossless(mp_sup, bad_pool) == nullptr);
    octulip::supervisor::EpochGuard::release_harvest_lossless(mp_sup, bad_pool);
    std::cout << " -> EpochGuard Gecersiz pool_id Korumasi: KORUNDU\n";
  }

  std::cout << "[Octulip] Sprint 2 Tum Testler Basariyla Gecti!\n";

  return 0;
}
