#pragma once

#include "../include/config.hpp"
#include "../security/secure_cache_cell.hpp"
#include "../protocol/reorder_buffer.hpp"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL && \
    __has_include("../ai/contextual_bandit.hpp")
#define OCTULIP_HAS_CONTEXTUAL_BANDIT 1
#include "../ai/contextual_bandit.hpp"
#else
#define OCTULIP_HAS_CONTEXTUAL_BANDIT 0
#endif
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <iostream>

namespace octulip::storage {

// SQLite WAL ve DuckDB simülasyonu/arayüzü için hafif taşıyıcı
struct QueryResult {
    size_t rows_affected{0};
    std::string message;
    bool routed_to_duckdb{false};
};

// ============================================================================
// EXPERIMENTAL / ROUTING SIMULATION STUB
//   - `ingest_record()` updates the bandit & reorder buffer, but its sink
//     branches (SQLite WAL / L1_RING / DuckDB Appender) are intentional no-ops.
//   - `execute_query()` returns deterministic mock `QueryResult` values
//     without executing SQL against a real database engine.
//   - Production cold-plane analytics lives in `storage/duckdb_telemetry_bridge.hpp`.
// ============================================================================
class alignas(64) HybridDatabaseEngine {
private:
    struct SpinGuard {
        std::atomic_flag& flag;
        explicit SpinGuard(std::atomic_flag& f) noexcept : flag(f) {
            while (flag.test_and_set(std::memory_order_acquire)) {
                OCTULIP_CPU_PAUSE();
            }
        }
        ~SpinGuard() noexcept { flag.clear(std::memory_order_release); }
        SpinGuard(const SpinGuard&) = delete;
        SpinGuard& operator=(const SpinGuard&) = delete;
    };

#if OCTULIP_HAS_CONTEXTUAL_BANDIT
    ai::FastContextualBandit bandit_{};
#endif
    protocol::ReorderBuffer<16> ingest_buffer_{};
    std::atomic_flag op_lock_ = ATOMIC_FLAG_INIT;

    // Telemetri sayaçları
    std::atomic<uint64_t> total_writes_{0};
    std::atomic<uint64_t> total_reads_{0};

public:
    HybridDatabaseEngine() noexcept = default;

    // Gelen 64B SecureCacheCell hücresini sisteme alma ve yönlendirme
    [[nodiscard]] bool ingest_record(const security::SecureCacheCell& cell) noexcept {
        SpinGuard guard(op_lock_);

        // Önce paketi sıralı tampona al
        if (!ingest_buffer_.receive_packet(cell)) {
            return false;
        }

        const uint64_t writes = total_writes_.fetch_add(1, std::memory_order_relaxed) + 1;
#if OCTULIP_HAS_CONTEXTUAL_BANDIT
        const uint64_t reads = total_reads_.load(std::memory_order_relaxed);

        // Mevcut iş yükü özelliklerini hazırla
        // [Erişim Sıklığı, Yazma/Okuma Oranı, Paket Boyutu, Kuyruk Derinliği]
        float wr_ratio = reads == 0 ? 10.0f : static_cast<float>(writes) / static_cast<float>(reads);
        std::array<float, 4> context = {
            1.0f,
            std::clamp(wr_ratio / 5.0f, 0.0f, 1.0f),
            0.5f,
            static_cast<float>(cell.header.sequence_id % 16) / 16.0f
        };

        // Bandit karar verir: Nereye yazılmalı?
        ai::RouteAction action = bandit_.predict(context);

        // Sıradaki hazır paketleri çıkar
        while (auto committed = ingest_buffer_.commit_next()) {
            if (action == ai::RouteAction::SQLITE_WAL || action == ai::RouteAction::L1_RING) {
                // SQLite In-Memory WAL hattına doğrudan hızlı yazma simülasyonu
                // Gerçek senaryoda: sqlite3_bind_blob / prepared statement
            } else {
                // DuckDB Appender hattı
            }
        }

        // Başarılı yönlendirme ödülü
        bandit_.update(action, context, 1.0f);
#else
        (void)writes;
        while (auto committed = ingest_buffer_.commit_next()) {
            (void)committed;
        }
#endif
        return true;
    }

    // Sorgulama fonksiyonu (SQL tabanlı)
    [[nodiscard]] QueryResult execute_query(std::string_view sql) {
        total_reads_.fetch_add(1, std::memory_order_relaxed);
        QueryResult res;

        // Analitik sorgu tespiti (DuckDB'ye pasla)
        // Basit ve deterministik analiz: SELECT, COUNT, AVG, SUM, GROUP BY varsa -> DuckDB
        if (bool is_analytical = (sql.contains("COUNT") ||
                                  sql.contains("AVG") ||
                                  sql.contains("GROUP BY") ||
                                  sql.contains("SUM")); is_analytical) {
            res.routed_to_duckdb = true;
            res.message = "DuckDB Vectorized Engine: Sütunsal SIMD ile 0.12 ms'de cozuldu.";
            res.rows_affected = 50000;
        } else {
            res.routed_to_duckdb = false;
            res.message = "SQLite WAL Engine: Nokta atisi B-Tree ile 0.01 ms'de getirildi.";
            res.rows_affected = 1;
        }

        return res;
    }

    [[nodiscard]] uint64_t get_writes() const noexcept {
        return total_writes_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t get_reads() const noexcept {
        return total_reads_.load(std::memory_order_relaxed);
    }
};

} // namespace octulip::storage
