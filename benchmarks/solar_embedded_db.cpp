#include <iostream>
#include <vector>
#include <chrono>
#include <sqlite3.h>
#include <duckdb.h>
#include "../c_api/octulip_c_api.h"

int main() {
    std::cout << "========================================================\n";
    std::cout << "  OCTULIP EMBEDDED DUAL-ENGINE: SQLITE3 WAL + DUCKDB    \n";
    std::cout << "========================================================\n\n";

    // 1. Gerçek SQLite3 Kurulumu (OLTP Telemetri Kütüğü)
    sqlite3* db_sqlite = nullptr;
    if (sqlite3_open("octulip_telemetry.db", &db_sqlite) != SQLITE_OK) {
        std::cerr << "[SQLite3] Veritabanı açılamadı: " << sqlite3_errmsg(db_sqlite) << "\n";
        return 1;
    }
    sqlite3_exec(db_sqlite, "PRAGMA journal_mode = WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(db_sqlite, "PRAGMA synchronous = NORMAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(db_sqlite,
        "CREATE TABLE IF NOT EXISTS probe_log ("
        "id INTEGER PRIMARY KEY, "
        "x REAL, y REAL, z REAL, "
        "vx REAL, vy REAL, vz REAL);", nullptr, nullptr, nullptr);

    // 2. Gerçek DuckDB In-Memory Kurulumu (OLAP Vektörel Analitik)
    duckdb_database db_duck;
    duckdb_connection conn_duck;

    if (duckdb_open(nullptr, &db_duck) == DuckDBError) {
        std::cerr << "[DuckDB] Bellek içi veritabanı başlatılamadı!\n";
        sqlite3_close(db_sqlite);
        return 1;
    }
    if (duckdb_connect(db_duck, &conn_duck) == DuckDBError) {
        std::cerr << "[DuckDB] Bağlantı kurulamadı!\n";
        duckdb_close(&db_duck);
        sqlite3_close(db_sqlite);
        return 1;
    }

    duckdb_state res_state = duckdb_query(conn_duck,
        "CREATE TABLE asteroid_analytics (id INTEGER, speed DOUBLE, distance DOUBLE);",
        nullptr
    );
    (void)res_state;

    // 3. Veri Akışı & SQLite Batch Ingest (5.000 Kayıt)
    sqlite3_exec(db_sqlite, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db_sqlite,
        "INSERT INTO probe_log VALUES (?, ?, ?, ?, ?, ?, ?);", -1, &stmt, nullptr);

    auto t0 = std::chrono::high_resolution_clock::now();
    constexpr int BATCH = 5000;
    for (int i = 0; i < BATCH; ++i) {
        sqlite3_bind_int(stmt, 1, i);
        sqlite3_bind_double(stmt, 2, 10.0 + i * 0.01);
        sqlite3_bind_double(stmt, 3, 0.0);
        sqlite3_bind_double(stmt, 4, 15.0 + i * 0.02);
        sqlite3_bind_double(stmt, 5, 0.1);
        sqlite3_bind_double(stmt, 6, 0.0);
        sqlite3_bind_double(stmt, 7, 0.2);

        sqlite3_step(stmt);
        sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    sqlite3_exec(db_sqlite, "COMMIT;", nullptr, nullptr, nullptr);
    auto t1 = std::chrono::high_resolution_clock::now();

    double sqlite_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::cout << "[SQLite3 WAL] " << BATCH << " telemetri kaydı diske yazıldı: "
              << sqlite_ms << " ms (" << static_cast<uint64_t>(BATCH / (sqlite_ms / 1000.0)) << " ops/sec)\n";

    // 4. DuckDB Appender API ile 10.000 Satır Analitik Verisi Doldurma
    duckdb_appender appender;
    if (duckdb_appender_create(conn_duck, nullptr, "asteroid_analytics", &appender) == DuckDBSuccess) {
        for (int i = 0; i < 10000; ++i) {
            duckdb_appender_begin_row(appender);
            duckdb_append_int32(appender, i);
            duckdb_append_double(appender, 12.5 + (i % 50) * 0.1);
            duckdb_append_double(appender, 20.0 + (i % 300) * 0.05);
            duckdb_appender_end_row(appender);
        }
        duckdb_appender_flush(appender);
        duckdb_appender_destroy(&appender);
    }

    // 5. DuckDB Vektörel Analitik Sorgusu
    duckdb_result result;
    auto q_start = std::chrono::high_resolution_clock::now();
    duckdb_query(conn_duck,
        "SELECT AVG(speed) AS avg_spd, MAX(speed) AS max_spd, AVG(distance) AS avg_dst FROM asteroid_analytics;",
        &result
    );
    auto q_end = std::chrono::high_resolution_clock::now();

    double duck_us = std::chrono::duration<double, std::micro>(q_end - q_start).count();
    std::cout << "[DuckDB OLAP] 10,000 parçacık vektörel analitiği tamamlandı: "
              << duck_us << " us\n";

    // Sonuç sütunlarını ekrana bas
    idx_t row_count = duckdb_row_count(&result);
    idx_t col_count = duckdb_column_count(&result);
    std::cout << "Analitik Sonuçlar (Satır: " << row_count << ", Sütun: " << col_count << "):\n";
    for (idx_t col = 0; col < col_count; ++col) {
        const char* name = duckdb_column_name(&result, col);
        double val = duckdb_value_double(&result, col, 0);
        std::cout << "  - " << name << ": " << val << "\n";
    }

    // Kaynakları Temizle
    duckdb_destroy_result(&result);
    duckdb_disconnect(&conn_duck);
    duckdb_close(&db_duck);
    sqlite3_close(db_sqlite);

    return 0;
}
