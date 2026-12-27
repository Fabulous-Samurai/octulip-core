#pragma once

// ============================================================================
// storage/duckdb_telemetry_bridge.hpp
//
// Hot path'i KESMEDEN RAM, performans ve Sentinel izolasyon metriklerini
// DuckDB'ye aktaran asenkron kopru.
//   - TelemetrySample : 64B standard-layout + trivially-copyable POD.
//   - SpscRing        : std::atomic uyesi YOK; duz uint64_t indeksler +
//                       sinirda std::atomic_ref.
//   - Cold Thread     : Ayri cekirdekte duckdb_appender ile sutunsal yazim.
// ============================================================================

#include "include/config.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if __has_include(<duckdb.h>)
#include <duckdb.h>
#define OCTULIP_HAS_DUCKDB_C_API 1
#else
#define OCTULIP_HAS_DUCKDB_C_API 0
#endif

#if defined(_WIN32)
#include "core/win_compat.h"
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace octulip::storage {

// Tek cache-line (64B) POD — standard-layout & trivially-copyable garanti
struct alignas(64) TelemetrySample {
    uint64_t timestamp_ns{0};
uint64_t tasks_executed{0};
uint64_t tasks_stolen{0};
uint64_t failed_steals{0};
uint64_t supervisor_active_bytes{0};
uint64_t supervisor_capacity_bytes{0};
uint16_t alloc_misses{0};
uint16_t sentinel_isolations{0};
int32_t  bandit_arm{0};
float    p99_latency_us{0.0f};
float    bandit_reward{0.0f};
};
static_assert(sizeof(TelemetrySample) == 64, "TelemetrySample 64 bayt olmalidir!");
static_assert(std::is_standard_layout_v<TelemetrySample>, "Standard-layout olmali!");
static_assert(std::is_trivially_copyable_v<TelemetrySample>, "Trivially-copyable olmali!");

// Sade SPSC halka: sinif icinde std::atomic uyesi yok
template <typename T>
class SpscRing {
    static_assert(std::is_trivially_copyable_v<T>, "Ring elemani trivially-copyable olmali!");
    public:
    explicit SpscRing(size_t capacity)
    : mask_(capacity - 1), slots_(capacity) {}

    bool push(const T& item) noexcept {
        const uint64_t tail = tail_;
        if (const uint64_t head = std::atomic_ref<uint64_t>(head_).load(std::memory_order_acquire); tail - head >= slots_.size()) return false;

        slots_[tail & mask_] = item;
        std::atomic_ref<uint64_t>(tail_).store(tail + 1, std::memory_order_release);
        return true;
    }

    bool pop(T& out) noexcept {
        const uint64_t head = head_;
        if (const uint64_t tail = std::atomic_ref<uint64_t>(tail_).load(std::memory_order_acquire); head == tail) return false;

        out = slots_[head & mask_];
        std::atomic_ref<uint64_t>(head_).store(head + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool empty() const noexcept {
        return std::atomic_ref<const uint64_t>(head_).load(std::memory_order_acquire) ==
            std::atomic_ref<const uint64_t>(tail_).load(std::memory_order_acquire);
    }

    private:
    const size_t mask_;
    std::vector<T> slots_;
    alignas(64) uint64_t head_{0};
    alignas(64) uint64_t tail_{0};
};

struct DuckDBBridgeConfig {
    std::string db_path{":memory:"};
    std::string memory_limit{"256MB"};
    uint32_t    duckdb_threads{1};
    int32_t     cold_core_id{-1};
    size_t      ring_capacity{16384};
    uint32_t    flush_batch_size{256};
    uint32_t    idle_sleep_ms{5};
};

class DuckDBTelemetryBridge {
    public:
    explicit DuckDBTelemetryBridge(DuckDBBridgeConfig cfg = {})
    : cfg_(std::move(cfg)),
    ring_(cfg_.ring_capacity) {}

    ~DuckDBTelemetryBridge() {
        stop();
    }

    DuckDBTelemetryBridge(const DuckDBTelemetryBridge&)            = delete;
    DuckDBTelemetryBridge& operator=(const DuckDBTelemetryBridge&) = delete;

    [[nodiscard]] bool start() {
        if (std::atomic_ref<uint32_t>(running_).load(std::memory_order_acquire)) return true;

        #if OCTULIP_HAS_DUCKDB_C_API
        if (duckdb_open(cfg_.db_path.c_str(), &db_) == DuckDBError) return false;
        if (duckdb_connect(db_, &con_) == DuckDBError) {
            duckdb_close(&db_);
            return false;
        }

        const std::array<std::string, 3> stmts = {
            std::format("SET threads TO {};", cfg_.duckdb_threads),
            std::format("SET memory_limit = '{}';", cfg_.memory_limit),
            "CREATE TABLE IF NOT EXISTS ram_perf_telemetry ("
            "  ts_ns UBIGINT, tasks_executed UBIGINT, tasks_stolen UBIGINT, failed_steals UBIGINT,"
            "  ram_active_bytes UBIGINT, ram_capacity_bytes UBIGINT,"
            "  alloc_misses USMALLINT, sentinel_isolations USMALLINT,"
            "  bandit_arm INTEGER, p99_latency_us FLOAT, bandit_reward FLOAT);"
        };

        for (const auto& sql : stmts) {
            duckdb_result res{};
            if (duckdb_query(con_, sql.c_str(), &res) == DuckDBError) {
                duckdb_destroy_result(&res);
                duckdb_disconnect(&con_);
                duckdb_close(&db_);
                return false;
            }
            duckdb_destroy_result(&res);
        }

        if (duckdb_appender_create(con_, nullptr, "ram_perf_telemetry", &appender_) == DuckDBError) {
            if (appender_) { duckdb_appender_destroy(&appender_); appender_ = nullptr; }
            duckdb_disconnect(&con_);
            duckdb_close(&db_);
            con_ = nullptr;
            db_ = nullptr;
            return false;
        }
        #endif

        std::atomic_ref<uint32_t>(running_).store(1, std::memory_order_release);
        io_thread_ = std::jthread([this]() { io_worker_loop(); });
        return true;
    }

    void stop() {
        if (std::atomic_ref<uint32_t>(running_).exchange(0, std::memory_order_acq_rel) == 0) return;
        if (io_thread_.joinable()) io_thread_.join();
        #if OCTULIP_HAS_DUCKDB_C_API
        if (appender_) {
            duckdb_appender_flush(appender_);
            duckdb_appender_destroy(&appender_);
            appender_ = nullptr;
        }
        if (con_) { duckdb_disconnect(&con_); con_ = nullptr; }
        if (db_)  { duckdb_close(&db_);       db_  = nullptr; }
        #endif
    }

    // HOT PATH API: Sifir bloklama (ring doluysa ornegi dusurur)
    bool push_sample(const TelemetrySample& sample) noexcept {
        if (ring_.push(sample)) return true;
        std::atomic_ref<uint64_t>(dropped_samples_).fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    [[nodiscard]] uint64_t persisted_count() const noexcept {
        return std::atomic_ref<const uint64_t>(persisted_samples_).load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint64_t dropped_count() const noexcept {
        return std::atomic_ref<const uint64_t>(dropped_samples_).load(std::memory_order_relaxed);
    }

    struct WindowSummary {
        double   avg_p99_us{0.0};
        double   avg_ram_utilization{0.0};
        uint64_t total_isolations{0};
        uint64_t sample_count{0};
        bool     ok{false};
    };

    [[nodiscard]] WindowSummary query_recent_summary(uint32_t last_n = 1000) const noexcept {
        WindowSummary out{};
        #if OCTULIP_HAS_DUCKDB_C_API
        if (!db_) return out;
        duckdb_connection qcon = nullptr;
        if (duckdb_connect(db_, &qcon) == DuckDBError) return out;

        std::string sql = std::format(
        "SELECT COALESCE(AVG(p99_latency_us), 0.0), "
        "       COALESCE(AVG(CAST(ram_active_bytes AS DOUBLE) / NULLIF(ram_capacity_bytes, 0)), 0.0), "
        "       COALESCE(MAX(sentinel_isolations), 0), "
        "       COUNT(*) "
        "FROM (SELECT p99_latency_us, ram_active_bytes, ram_capacity_bytes, sentinel_isolations "
        "      FROM ram_perf_telemetry ORDER BY ts_ns DESC LIMIT {});",
        last_n);

        duckdb_result res{};
        if (duckdb_query(qcon, sql.c_str(), &res) == DuckDBSuccess && duckdb_row_count(&res) > 0) {
            out.avg_p99_us          = duckdb_value_double(&res, 0, 0);
            out.avg_ram_utilization = duckdb_value_double(&res, 1, 0);
            out.total_isolations    = duckdb_value_uint64(&res, 2, 0);
            out.sample_count        = duckdb_value_uint64(&res, 3, 0);
            out.ok = true;
        }
        duckdb_destroy_result(&res);
        duckdb_disconnect(&qcon);
        #else
        (void)last_n;
        #endif
        return out;
    }

    private:
    void pin_cold_thread() const noexcept {
        #if defined(_WIN32)
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        if (cfg_.cold_core_id >= 0 && cfg_.cold_core_id < 64) {
            ::SetThreadAffinityMask(::GetCurrentThread(), 1ULL << cfg_.cold_core_id);
        }
        #elif defined(__linux__)
        if (cfg_.cold_core_id >= 0) {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cfg_.cold_core_id, &set);
            pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set);
        }
        #endif
    }

    void flush_batch(const std::vector<TelemetrySample>& batch) noexcept {
        if (batch.empty()) return;
        #if OCTULIP_HAS_DUCKDB_C_API
        if (!appender_) return;
        for (const auto& s : batch) {
            duckdb_append_uint64(appender_, s.timestamp_ns);
            duckdb_append_uint64(appender_, s.tasks_executed);
            duckdb_append_uint64(appender_, s.tasks_stolen);
            duckdb_append_uint64(appender_, s.failed_steals);
            duckdb_append_uint64(appender_, s.supervisor_active_bytes);
            duckdb_append_uint64(appender_, s.supervisor_capacity_bytes);
            duckdb_append_uint16(appender_, s.alloc_misses);
            duckdb_append_uint16(appender_, s.sentinel_isolations);
            duckdb_append_int32(appender_,  s.bandit_arm);
            duckdb_append_float(appender_,  s.p99_latency_us);
            duckdb_append_float(appender_,  s.bandit_reward);
            duckdb_appender_end_row(appender_);
        }
        duckdb_appender_flush(appender_);
        #endif
        std::atomic_ref<uint64_t>(persisted_samples_).fetch_add(batch.size(), std::memory_order_relaxed);
    }

    void io_worker_loop() {
        pin_cold_thread();
        std::vector<TelemetrySample> batch;
        batch.reserve(cfg_.flush_batch_size);

        while (std::atomic_ref<uint32_t>(running_).load(std::memory_order_acquire) || !ring_.empty()) {
            batch.clear();
            TelemetrySample s;
            while (batch.size() < cfg_.flush_batch_size && ring_.pop(s)) {
                batch.push_back(s);
            }
            if (!batch.empty()) {
                flush_batch(batch);
            } else if (std::atomic_ref<uint32_t>(running_).load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(cfg_.idle_sleep_ms));
            }
        }
    }

    DuckDBBridgeConfig cfg_;
    SpscRing<TelemetrySample> ring_;
    std::jthread io_thread_;
    uint32_t running_{0};
    uint64_t persisted_samples_{0};
    uint64_t dropped_samples_{0};

    #if OCTULIP_HAS_DUCKDB_C_API
    duckdb_database   db_{nullptr};
    duckdb_connection con_{nullptr};
    duckdb_appender   appender_{nullptr};
    #endif
};

} // namespace octulip::storage
