#include "../protocol/reorder_buffer.hpp"
#include <iostream>
#include <cassert>
#include <vector>

using namespace octulip::protocol;
using namespace octulip::security;

int main() {
    std::cout << "[Sprint 9] ReorderBuffer Dogrulamasi Baslatiliyor...\n";

    ReorderBuffer<8> rob;

    // 4 Farklı paket oluşturalım
    SecureCacheCell c1{}, c2{}, c3{}, c4{};
    c1.header.sequence_id = 1; c1.payload.floats[0] = 100.0f;
    c2.header.sequence_id = 2; c2.payload.floats[0] = 200.0f;
    c3.header.sequence_id = 3; c3.payload.floats[0] = 300.0f;
    c4.header.sequence_id = 4; c4.payload.floats[0] = 400.0f;

    // 1. Sıra dışı fırlatma senaryosu: Önce 3 ve 2 geliyor
    assert(rob.receive_packet(c3) == true);
    assert(rob.receive_packet(c2) == true);

    // 1 henüz gelmediği için commit boş dönmeli
    assert(rob.commit_next().has_value() == false);
    std::cout << "  -> Henuz 1 gelmedi, commit engellendi: BASARILI\n";

    // 2. Pencere aşım testi (WindowSize = 8, expected = 1, seq = 12 reddedilmeli)
    SecureCacheCell c_overflow{};
    c_overflow.header.sequence_id = 12;
    assert(rob.receive_packet(c_overflow) == false);
    std::cout << "  -> Pencere disi paket reddi: BASARILI\n";

    // 3. Nihayet 1 geliyor
    assert(rob.receive_packet(c1) == true);

    // Şimdi ardışık commit zinciri çalışmalı: 1, 2, 3 sırayla çıkmalı
    [[maybe_unused]] auto p1 = rob.commit_next();
    assert(p1.has_value() && p1->header.sequence_id == 1);

    [[maybe_unused]] auto p2 = rob.commit_next();
    assert(p2.has_value() && p2->header.sequence_id == 2);

    [[maybe_unused]] auto p3 = rob.commit_next();
    assert(p3.has_value() && p3->header.sequence_id == 3);

    // 4 henüz gelmedi, tekrar durmalı
    assert(rob.commit_next().has_value() == false);

    // 4. Son parça (4) geliyor ve commit ediliyor
    assert(rob.receive_packet(c4) == true);
    [[maybe_unused]] auto p4 = rob.commit_next();
    assert(p4.has_value() && p4->header.sequence_id == 4);

    std::cout << "  -> In-Order Delivery (1 -> 2 -> 3 -> 4) Kusursuz Saglandi!\n";
    std::cout << "[Sprint 9] ReorderBuffer Dogrulamasi Tamamlandi.\n";
    return 0;
}
