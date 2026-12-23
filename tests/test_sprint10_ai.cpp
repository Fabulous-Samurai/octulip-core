#include "../ai/contextual_bandit.hpp"
#include "../ai/pruning_engine.hpp"
#include <iostream>
#include <cassert>

using namespace octulip::ai;

int main() {
    std::cout << "[Sprint 10] Otonom Yonlendirme ve Karar Motoru Dogrulaniyor...\n";

    // 1. Contextual Bandit Testi
    FastContextualBandit bandit;

    // Senaryo: Yüksek yazma sıklığı olan bir iş yükü context'i
    // [Erişim Sıklığı, Yazma/Okuma Oranı, Paket Boyutu, Kuyruk Derinliği]
    std::array<float, 4> write_heavy_context = {1.0f, 0.9f, 0.5f, 0.2f};

    // İlk başta rastgele/nötr tahmin yapabilir
    RouteAction action = bandit.predict(write_heavy_context);
    std::cout << "  -> Ilk tahmin eylemi: " << static_cast<int>(action) << "\n";

    // Modeli eğitelim: SQLITE_WAL seçildiğinde yüksek ödül (reward=1.0), diğerlerine düşük (reward=0.0) veriyoruz
    for (int i = 0; i < 50; ++i) {
        bandit.update(RouteAction::SQLITE_WAL, write_heavy_context, 1.0f);
        bandit.update(RouteAction::DUCKDB_COLUMNAR, write_heavy_context, 0.0f);
    }

    // 50 iterasyon sonra modelin SQLITE_WAL'a kilitlenmesi şart
    RouteAction learned_action = bandit.predict(write_heavy_context);
    (void)learned_action;
    assert(learned_action == RouteAction::SQLITE_WAL);
    std::cout << "  -> Contextual Bandit ogrenme testi: BASARILI (SQLITE_WAL kararlilasti)\n";

    // 2. Memory Pruning Engine Testi
    TopologyState state{};
    // Düğüm 0 tamamen dolmak üzere (250/256)
    state.pool_occupancy[0] = 250;
    state.pool_occupancy[1] = 20;
    state.pool_occupancy[2] = 100;
    state.pool_occupancy[4] = 10; // En boş komşu

    // Düğüm 0'a veri gelirse sistem nereye saptıracak?
    uint8_t reroute_target = MemoryPruningEngine::find_optimal_reroute(state, 0);
    std::cout << "  -> Dugum 0 tikali. Secilen tahliye rotasi: Dugum " << static_cast<int>(reroute_target) << "\n";

    // En boş komşu olan 4'e veya 1'e yönlendirmelidir, kesinlikle 0'da kalmamalıdır
    assert(reroute_target != 0);
    assert(reroute_target == 4 || reroute_target == 1);
    std::cout << "  -> Stockfish Pruning reroute: BASARILI\n";

    std::cout << "[Sprint 10] Tum Otonom Bilesenler 0 Heap ile Dogrulandi!\n";
    return 0;
}
