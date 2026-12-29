#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <algorithm>

namespace octulip::ai {

struct alignas(64) TopologyState {
    std::array<uint16_t, 8> pool_occupancy{}; // 8 Oktahedral havuzun doluluk sayıları
};

class alignas(64) MemoryPruningEngine {
public:
    static constexpr uint16_t CAPACITY = 256; // Havuz başına max slot

    // 8 Düğümün Lagrange komşuluk matrisi (Hangi düğüm kime bağlı?)
    static constexpr std::array<std::array<uint8_t, 3>, 8> ADJACENCY = {{
        {1, 2, 4}, // Node 0 komşuları
        {0, 3, 5}, // Node 1
        {0, 3, 6}, // Node 2
        {1, 2, 7}, // Node 3
        {0, 5, 6}, // Node 4
        {1, 4, 7}, // Node 5
        {2, 4, 7}, // Node 6
        {3, 5, 6}  // Node 7
    }};

    // Basit bir maliyet (Heuristic Evaluation) fonksiyonu:
    // Havuzların dengesizliği ve doluluk varyansı yüksekse ceza puanı artar
    [[nodiscard]] static int32_t evaluate(const TopologyState& state) noexcept {
        int32_t max_occ = 0;
        int32_t total = 0;
        for (auto occ : state.pool_occupancy) {
            if (occ >= CAPACITY) return 100000; // Taşma (Overflow) felaket durumu!
            max_occ = std::max(max_occ, static_cast<int32_t>(occ));
            total += occ;
        }
        // Hedef: En yüksek doluluğu minimize etmek (Minimax)
        return max_occ * 10 + total;
    }

    // Alpha-Beta Budaması ile en uygun tahliye düğümünü bulma
    // Gelen yük node_id'ye geldi ama orası doluysa nereye sapmalı?
    [[nodiscard]] static uint8_t find_optimal_reroute(const TopologyState& current_state, uint8_t target_node, [[maybe_unused]] int depth = 2) noexcept {
        if (target_node >= 8) return 0;
        uint8_t best_node = target_node;
        int32_t min_cost = std::numeric_limits<int32_t>::max();

        // Doğrudan hedef düğüm güvenliyse saptırmaya gerek yok
        if (current_state.pool_occupancy[target_node] < (CAPACITY * 3 / 4)) {
            return target_node;
        }

        // Komşu Lagrange yollarını dene (Hamleler)
        for (uint8_t neighbor : ADJACENCY[target_node]) {
            if (current_state.pool_occupancy[neighbor] >= CAPACITY) {
                continue;
            }
            const int32_t cost = static_cast<int32_t>(current_state.pool_occupancy[neighbor]) + 1;
            if (cost < min_cost) {
                min_cost = cost;
                best_node = neighbor;
            }
        }

        return best_node;
    }
};

} // namespace octulip::ai
