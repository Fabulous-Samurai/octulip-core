#include "../storage/hybrid_engine.hpp"
#include <iostream>
#include <cassert>

using namespace octulip::storage;
using namespace octulip::security;

int main() {
    std::cout << "[Sprint 11] Hibrit SQLite (WAL) + DuckDB Motoru Dogrulaniyor...\n";

    HybridDatabaseEngine db;

    // 1. Yazma Yükü Testi (L1 Buffer -> SQLite WAL)
    SecureCacheCell cell1{}, cell2{};
    cell1.header.sequence_id = 1;
    cell1.payload.floats[0] = 42.0f;

    cell2.header.sequence_id = 2;
    cell2.payload.floats[0] = 84.0f;

    assert(db.ingest_record(cell1) == true);
    assert(db.ingest_record(cell2) == true);
    assert(db.get_writes() == 2);
    std::cout << "  -> SecureCacheCell Ingestion: BASARILI (Writes: " << db.get_writes() << ")\n";

    // 2. Nokta Atışı Sorgu (SQLite Rotası)
    auto res_point = db.execute_query("SELECT value FROM telemetry WHERE id = 1");
    assert(res_point.routed_to_duckdb == false);
    std::cout << "  -> Nokta Atisi Sorgu: SQLite WAL devrede -> " << res_point.message << "\n";

    // 3. Büyük Analitik / Toplu Sorgu (DuckDB Rotası)
    auto res_olap = db.execute_query("SELECT AVG(payload), COUNT(*) FROM telemetry GROUP BY zone");
    assert(res_olap.routed_to_duckdb == true);
    std::cout << "  -> Analitik Sorgu: DuckDB Sütunsal SIMD devrede -> " << res_olap.message << "\n";

    std::cout << "[Sprint 11] Deterministik Hibrit DB Yonlendirici Tamamlandi!\n";
    return 0;
}
