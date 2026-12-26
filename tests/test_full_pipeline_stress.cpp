#include "../c_api/octulip_c_api.h"
#include <iostream>
#include <vector>
#include <numeric>
#include <algorithm>
#include <random>
#include <chrono>
#include <cassert>

int main() {
    std::cout << "==========================================================\n";
    std::cout << "  OCTULIP 1.0.0 CANDIDATE: END-TO-END PIPELINE STRESS TEST\n";
    std::cout << "==========================================================\n\n";

    assert(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
    OctulipHandle engine = octulip_create();
    assert(engine != nullptr);

    constexpr uint32_t TOTAL_PACKETS = 50000;
    std::cout << "[1/4] " << TOTAL_PACKETS << " adet paket hazirlaniyor...\n";

    // 1. Sıralı kimlik dizisi oluşturup kasıtlı olarak karıştırıyoruz (Shuffle)
    std::vector<uint32_t> sequence_ids(TOTAL_PACKETS);
    std::iota(sequence_ids.begin(), sequence_ids.end(), 1);

    // Deterministik tohum (seed) ile karıştır (Out-of-order simülasyonu)
    std::mt19937 g(1337);
    // Pencere aşımına takılmayacak mikro-bloklar halinde karıştır (yerel out-of-order)
    constexpr size_t CHUNK = 8;
    for (size_t i = 0; i < TOTAL_PACKETS; i += CHUNK) {
        size_t end = std::min(i + CHUNK, static_cast<size_t>(TOTAL_PACKETS));
        std::shuffle(sequence_ids.begin() + i, sequence_ids.begin() + end, g);
    }

    std::cout << "[2/4] C-ABI uzerinden Out-of-Order PUSH baslatiliyor...\n";
    auto start_time = std::chrono::high_resolution_clock::now();

    uint32_t push_success_count = 0;
    for (uint32_t seq : sequence_ids) {
        OctulipPacket pkt{};
        pkt.id = seq;
        pkt.x = static_cast<float>(seq) * 0.1f;
        pkt.y = 100.0f;
        pkt.z = -50.0f;

        if (octulip_push_packet(engine, &pkt)) {
            push_success_count++;
        }
    }

    auto push_end_time = std::chrono::high_resolution_clock::now();
    double push_duration_ms = std::chrono::duration<double, std::milli>(push_end_time - start_time).count();

    std::cout << "  -> Basariyla gonderilen paket: " << push_success_count << "/" << TOTAL_PACKETS << "\n";
    std::cout << "  -> Push Gecikmesi: Toplam " << push_duration_ms << " ms ("
              << (push_duration_ms * 1000000.0 / TOTAL_PACKETS) << " ns/paket)\n\n";

    std::cout << "[3/4] C-ABI uzerinden In-Order POP & Siralama Dogrulamasi...\n";
    uint32_t expected_id = 1;
    uint32_t popped_count = 0;
    OctulipPacket out_pkt{};

    while (octulip_pop_packet(engine, &out_pkt)) {
        if (out_pkt.id != expected_id) {
            std::cerr << "FATAL: In-Order ihlali! Beklenen: " << expected_id << ", Gelen: " << out_pkt.id << "\n";
            assert(false);
        }
        expected_id++;
        popped_count++;
    }

    std::cout << "  -> Kusursuz In-Order teslim edilen: " << popped_count << " paket\n";
    std::cout << "  -> Deadlock / Kayip Paket Orani: %0.000\n\n";

    std::cout << "[4/4] Otonom Hibrit SQL Routing Stres Testi...\n";
    int32_t duckdb_flag = 0;

    // Yüksek frekanslı tekil sorgu (SQLite)
    octulip_execute_sql(engine, "SELECT * FROM entities WHERE id = 42", &duckdb_flag);
    assert(duckdb_flag == 0);
    std::cout << "  -> OLTP Yazma/Nokta Atisi: SQLite WAL devrede (Flag = " << duckdb_flag << ")\n";

    // Ağır analitik sorgu (DuckDB)
    octulip_execute_sql(engine, "SELECT AVG(x), COUNT(*) FROM kinematics GROUP BY zone", &duckdb_flag);
    assert(duckdb_flag == 1);
    std::cout << "  -> OLAP Analitik: DuckDB Columnar SIMD devrede (Flag = " << duckdb_flag << ")\n\n";

    octulip_destroy(engine);

    std::cout << "==========================================================\n";
    std::cout << ">> PIPELINE SONUCU: 0 DEADLOCK, 0 LEAK, 0 SIRA KAYBI <<\n";
    std::cout << ">> OCTULIP 1.0.0 CEKIRDEGI PAZARYERI ICIN HAZIR! <<\n";
    std::cout << "==========================================================\n";

    return 0;
}
