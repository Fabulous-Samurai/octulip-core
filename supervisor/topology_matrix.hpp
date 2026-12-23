#pragma once

#include "../include/config.hpp"
#include <array>
#include <cstdint>
#include <cstddef>

namespace octulip::supervisor {

// Oktahedral topolojide her yüzün (havuzun) tam olarak 3 komşu kenarı vardır cc.
inline constexpr size_t EDGES_PER_POOL = 3;

// 8 Yüzlü Oktahedron Sabit Komşuluk Tablosu (Dual Graph Eşlemesi)
// Her havuzun 3 kenarı [Kenar 0, Kenar 1, Kenar 2] hangi komşu havuzlara bağlanır:
inline constexpr std::array<std::array<uint8_t, EDGES_PER_POOL>, core::POOL_COUNT> OCTAHEDRAL_ADJACENCY = {{
    /* Pool 0 (Kuzey-1): */ {1, 2, 4},
    /* Pool 1 (Kuzey-2): */ {0, 3, 5},
    /* Pool 2 (Kuzey-3): */ {0, 3, 6},
    /* Pool 3 (Kuzey-4): */ {1, 2, 7},
    /* Pool 4 (Güney-1): */ {0, 5, 6},
    /* Pool 5 (Güney-2): */ {1, 4, 7},
    /* Pool 6 (Güney-3): */ {2, 4, 7},
    /* Pool 7 (Güney-4): */ {3, 5, 6}
}};

// Çift yönlü kenar simetrisini derleme zamanında doğrulama (Lagrange Köprü Güvencesi)
constexpr bool verify_octahedral_symmetry() noexcept {
    for (uint8_t src = 0; src < core::POOL_COUNT; ++src) {
        for (size_t edge = 0; edge < EDGES_PER_POOL; ++edge) {
            const uint8_t dst = OCTAHEDRAL_ADJACENCY[src][edge];
            if (dst >= core::POOL_COUNT || dst == src) return false;

            // Karşı havuzun kenarlarından biri mutlaka kaynağa geri dönmelidir
            bool found_back_edge = false;
            for (size_t back_edge = 0; back_edge < EDGES_PER_POOL; ++back_edge) {
                if (OCTAHEDRAL_ADJACENCY[dst][back_edge] == src) {
                    found_back_edge = true;
                    break;
                }
            }
            if (!found_back_edge) return false;
        }
    }
    return true;
}

static_assert(verify_octahedral_symmetry(), "Oktahedral komşuluk simetrisi bozuk!");

// Hızlı bitmask komşuluk çözümleyicisi
[[nodiscard]] constexpr uint8_t get_neighbor_pool(uint8_t pool_id, uint8_t edge_index) noexcept {
    return OCTAHEDRAL_ADJACENCY[pool_id & 0x07][edge_index % EDGES_PER_POOL];
}

} // namespace octulip::supervisor
