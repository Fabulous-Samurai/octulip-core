#include "../supervisor/memory_supervisor.hpp"
#include "../supervisor/topology_matrix.hpp"
#include <cassert>
#include <iostream>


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
      assert(neighbor != p && "Havuz kendisine komsu olamaz!");
      assert(neighbor < octulip::core::POOL_COUNT && "Gecersiz komsu havuz!");
    }
  }
  std::cout << " -> Oktahedral 12-Kenar Simetrisi: KUSURSUZ\n";

  // 2. Supervisor Başlatma
  octulip::supervisor::OctahedralMemorySupervisor supervisor;
  bool init_ok = supervisor.initialize();
  (void)init_ok;
  assert(init_ok && "Supervisor baslatilamadi!");

  // 3. FIFO Pipeline Yaşam Döngüsü (Feed -> Grain -> Harvest)
  const uint8_t test_pool = 0;

  // A. İlk Feed Slotu Alma ve Veri Yazma
  auto *f_bank1 = supervisor.grant_feed_slot(test_pool);
  assert(f_bank1 != nullptr && "Feed slot alinamadi!");
  f_bank1->data[0] = 0x42;
  supervisor.commit_feed(test_pool, 1024);
  assert(supervisor.get_feed_epoch(test_pool) == 1);

  // B. İkinci Feed Slotu (Fark = 1, izin verilmeli)
  auto *f_bank2 = supervisor.grant_feed_slot(test_pool);
  assert(f_bank2 != nullptr && "Ikinci feed slotu alinamadi!");
  f_bank2->data[0] = 0x43;
  supervisor.commit_feed(test_pool, 1024);
  assert(supervisor.get_feed_epoch(test_pool) == 2);

  // C. Üçüncü Feed Slotu Denemesi (Fark = 2, Geri Basınç Tarafından
  // Reddedilmeli!)
  auto *f_bank3_rejected = supervisor.grant_feed_slot(test_pool);
  (void)f_bank3_rejected;
  assert(f_bank3_rejected == nullptr &&
         "Geri basinc kuralı ihlal edildi (3. slot engellenmeliydi)!");
  std::cout << " -> Geri Basinc (feed_epoch - harvest_epoch < 2): KORUNDU\n";

  // D. Grain Slotu Tüketimi
  auto *g_bank1 = supervisor.grant_grain_slot(test_pool);
  (void)g_bank1;
  assert(g_bank1 != nullptr && "Grain slot alinamadi!");
  assert(g_bank1->data[0] == 0x42 && "Grain slotu hatali veriyi okudu!");
  supervisor.commit_grain(test_pool);

  // E. Harvest Slotu Tüketimi
  auto *h_bank1 = supervisor.grant_harvest_slot(test_pool);
  (void)h_bank1;
  assert(h_bank1 != nullptr && "Harvest slot alinamadi!");
  assert(h_bank1->data[0] == 0x42);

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

  // Pool 1, Pool 0'ın hasat verisini okumak için kilit alsın
  const auto *bridge_bank = supervisor.bridge_harvest_acquire(1, edge_to_pool0);
  (void)bridge_bank;
  assert(bridge_bank != nullptr && "Lagrange koprusu baglanamadi!");
  assert(bridge_bank->data[0] == 0x42 &&
         "Lagrange koprusu yanlis veriyi okudu!");

  // Komşu okurken serbest bırakma denemesi (BAŞARISIZ OLMALI!)
  bool released_prematurely = supervisor.release_harvest_slot(test_pool);
  (void)released_prematurely;
  assert(!released_prematurely &&
         "Lagrange kilitli bank erkenden serbest birakildi!");
  std::cout << " -> Lagrange Koprusu Okuma Guvenligi: KORUNDU\n";

  // Komşu okumayı bitirsin (target_epoch = 0)
  supervisor.bridge_harvest_release(1, edge_to_pool0, 0);

  // Şimdi serbest bırakılabilmeli
  bool released_ok = supervisor.release_harvest_slot(test_pool);
  (void)released_ok;
  assert(released_ok && "Bank serbest birakilamadi!");
  assert(supervisor.get_harvest_epoch(test_pool) == 1);

  // Artık 3. Feed slotu acilmis olmali
  auto *f_bank3_accepted = supervisor.grant_feed_slot(test_pool);
  (void)f_bank3_accepted;
  assert(f_bank3_accepted != nullptr && "Acilan yeni slota feed yazilamadi!");
  supervisor.commit_feed(test_pool, 512);

  std::cout << " -> FIFO Pipeline ve Lagrange Kopru Devri: KUSURSUZ\n";
  std::cout << "[Octulip] Sprint 2 Tum Testler Basariyla Gecti!\n";

  return 0;
}
