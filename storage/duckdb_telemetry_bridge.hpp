#pragma once

// ============================================================================
// storage/duckdb_telemetry_bridge.hpp
//
// Hot path'i KESMEDEN RAM, performans ve Sentinel izolasyon metriklerini
// DuckDB'ye aktaran asenkron kopru.
//   - TelemetrySample : 64B standard-layout + trivially-copyable POD.
//   - SpscRing        : Lock-free std::atomic<uint64_t> head_/tail_ indeksleri.
//   - Cold Thread     : Ayri cekirdekte duckdb_appender ile sutunsal yazim.
// ============================================================================

#include "include/config.hpp"
#include "include/telemetry/arrow_c_data.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef OCTULIP_HAS_DUCKDB_C_API
  #if __has_include(<duckdb.h>)
    #include <duckdb.h>
    #define OCTULIP_HAS_DUCKDB_C_API 1
  #else
    #define OCTULIP_HAS_DUCKDB_C_API 0
  #endif
#elif OCTULIP_HAS_DUCKDB_C_API
  #include <duckdb.h>
#endif

#if OCTULIP_HAS_DUCKDB_C_API && defined(DUCKDB_API_VERSION_AT_LEAST)
  #if DUCKDB_API_VERSION_AT_LEAST(1, 5, 6)
    #define OCTULIP_DUCKDB_HAS_ARROW_C_API 1
  #else
    #define OCTULIP_DUCKDB_HAS_ARROW_C_API 0
  #endif
#else
  #define OCTULIP_DUCKDB_HAS_ARROW_C_API 0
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

// SPSC halka tampon: tum indeks erisimleri std::atomic<uint64_t> ile yapilir.
// Uretici/tuketici yerel onbellekli indeksleri (cached_head_/cached_tail_) ve
// 64B padding ile cekirdekler arasi MESI ping-pong'u en aza indirir.
template <typename T>
class SpscRing {
    static_assert(std::is_trivially_copyable_v<T>, "Ring elemani trivially-copyable olmali!");
    static constexpr size_t kCacheLine = 64;
    static constexpr size_t kSlotPadding = (kCacheLine - 1) / sizeof(T) + 1;

    public:
    explicit SpscRing(size_t capacity)
    : capacity_(normalize_capacity(capacity)),
      mask_(capacity_ > 0 ? capacity_ - 1 : 0),
      slots_(capacity_ > 0 ? capacity_ + 2 * kSlotPadding : 0),
      data_(capacity_ > 0 ? slots_.data() + kSlotPadding : nullptr) {}

    SpscRing(const SpscRing&)            = delete;
    SpscRing& operator=(const SpscRing&) = delete;
    SpscRing(SpscRing&&)                 = delete;
    SpscRing& operator=(SpscRing&&)      = delete;

    bool push(const T& item) noexcept {
        const uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - cached_head_ >= capacity_) [[unlikely]] {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ >= capacity_) [[unlikely]] {
                return false;
            }
        }

        data_[tail & mask_] = item;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool pop(T& out) noexcept {
        const uint64_t head = head_.load(std::memory_order_relaxed);
        if (head == cached_tail_) [[unlikely]] {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) [[unlikely]] {
                return false;
            }
        }

        out = data_[head & mask_];
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) ==
               tail_.load(std::memory_order_acquire);
    }

    private:
    [[nodiscard]] static size_t normalize_capacity(size_t capacity) noexcept {
        if (capacity == 0) return 0;
        if (capacity > (std::numeric_limits<size_t>::max() >> 1)) return 0;
        const size_t n = std::bit_ceil(capacity);
        if (n > (std::numeric_limits<size_t>::max() - 2 * kSlotPadding)) return 0;
        return n;
    }

    alignas(kCacheLine) const size_t capacity_;
    const size_t mask_;
    std::vector<T> slots_;
    T* const data_;
    alignas(kCacheLine) std::atomic<uint64_t> tail_{0};
    alignas(kCacheLine) uint64_t cached_head_{0};
    alignas(kCacheLine) std::atomic<uint64_t> head_{0};
    alignas(kCacheLine) uint64_t cached_tail_{0};
};

struct DuckDBBridgeConfig {
    std::string db_path{":memory:"};
    std::string memory_limit{"256MB"};
    uint32_t    duckdb_threads{1};
    int32_t     cold_core_id{-1};
    size_t      ring_capacity{16384};
    uint32_t    flush_batch_size{256};
    uint32_t    idle_sleep_ms{5};
    bool        enable_vss_hnsw{false};
    bool        use_arrow_batch{true};
};

class DuckDBTelemetryBridge {
    public:
    explicit DuckDBTelemetryBridge(DuckDBBridgeConfig cfg = {})
    : cfg_(std::move(cfg)),
    ring_(cfg_.ring_capacity) {
        cfg_.flush_batch_size = std::max<uint32_t>(1, cfg_.flush_batch_size);
    }

    ~DuckDBTelemetryBridge() {
        stop();
    }

    DuckDBTelemetryBridge(const DuckDBTelemetryBridge&)            = delete;
    DuckDBTelemetryBridge& operator=(const DuckDBTelemetryBridge&) = delete;

    [[nodiscard]] bool start() {
        std::scoped_lock control_lock(control_mutex_);
        if (std::atomic_ref<uint32_t>(running_).load(std::memory_order_acquire)) return true;
        if (!is_valid_memory_limit(cfg_.memory_limit)) return false;

        #if OCTULIP_HAS_DUCKDB_C_API
        {
            std::scoped_lock db_lock(db_mutex_);
            close_db_locked();
            try {
                if (duckdb_open(cfg_.db_path.c_str(), &db_) == DuckDBError) {
                    close_db_locked();
                    return false;
                }
                if (duckdb_connect(db_, &con_) == DuckDBError) {
                    close_db_locked();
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
                        close_db_locked();
                        return false;
                    }
                    duckdb_destroy_result(&res);
                }

                if (duckdb_appender_create(con_, nullptr, "ram_perf_telemetry", &appender_) == DuckDBError) {
                    close_db_locked();
                    return false;
                }

                #if OCTULIP_DUCKDB_HAS_ARROW_C_API
                if (cfg_.use_arrow_batch) {
                    arrow_pool_.reserve(std::max<std::size_t>(1, static_cast<std::size_t>(duckdb_vector_size())));
                    telemetry::arrow::ScopedArrowSchema schema;
                    if (telemetry::arrow::export_storage_samples_schema(schema.raw())) {
                        duckdb_error_data err = duckdb_schema_from_arrow(con_, schema.raw(), &arrow_converted_schema_);
                        if (err != nullptr) {
                            duckdb_destroy_error_data(&err);
                            arrow_converted_schema_ = nullptr;
                        }
                    }
                }
                #endif

                vss_hnsw_ready_.store(false, std::memory_order_release);
                if (cfg_.enable_vss_hnsw) {
                    duckdb_result vres{};
                    const bool load_ok = duckdb_query(con_, "LOAD vss;", &vres) == DuckDBSuccess;
                    duckdb_destroy_result(&vres);
                    if (load_ok) {
                        duckdb_result tres{};
                        const bool tbl_ok = duckdb_query(
                            con_,
                            "CREATE TABLE IF NOT EXISTS ram_perf_vectors ("
                            "  ts_ns UBIGINT, bandit_arm INTEGER, p99_latency_us FLOAT, "
                            "  bandit_reward FLOAT, state_vec FLOAT[4]);",
                            &tres) == DuckDBSuccess;
                        duckdb_destroy_result(&tres);
                        if (tbl_ok) {
                            duckdb_result ires{};
                            const bool idx_ok = duckdb_query(
                                con_,
                                "CREATE INDEX IF NOT EXISTS ram_perf_hnsw_idx "
                                "  ON ram_perf_vectors USING HNSW (state_vec) WITH (metric = 'cosine');",
                                &ires) == DuckDBSuccess;
                            duckdb_destroy_result(&ires);
                            vss_hnsw_ready_.store(idx_ok, std::memory_order_release);
                        }
                    }
                }
            } catch (const std::bad_alloc&) {
                close_db_locked();
                return false;
            } catch (const std::format_error&) {
                close_db_locked();
                return false;
            }
        }
        #else
        vss_hnsw_ready_.store(false, std::memory_order_release);
        #endif

        std::atomic_ref<uint32_t>(running_).store(1, std::memory_order_release);
        try {
            io_thread_ = std::jthread([this]() { io_worker_loop(); });
        } catch (const std::system_error&) {
            std::atomic_ref<uint32_t>(running_).store(0, std::memory_order_release);
            #if OCTULIP_HAS_DUCKDB_C_API
            close_db_synchronized();
            #endif
            return false;
        }
        return true;
    }

    void stop() {
        std::scoped_lock control_lock(control_mutex_);
        if (std::atomic_ref<uint32_t>(running_).exchange(0, std::memory_order_acq_rel) == 0) return;
        if (io_thread_.joinable()) io_thread_.join();
        close_db_synchronized();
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

    [[nodiscard]] uint64_t failed_flush_count() const noexcept {
        return failed_flushes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool vss_hnsw_enabled() const noexcept {
        return vss_hnsw_ready_.load(std::memory_order_acquire);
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
        try {
            std::scoped_lock db_lock(db_mutex_);
            if (!db_) return out;
            duckdb_connection qcon = nullptr;
            if (duckdb_connect(db_, &qcon) == DuckDBError) return out;

            const std::string sql = std::format(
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
        } catch (const std::exception&) {
            return out;
        }
        #else
        (void)last_n;
        #endif
        return out;
    }

    struct VectorSimilarityMatch {
        uint64_t timestamp_ns{0};
        int32_t  bandit_arm{0};
        float    p99_latency_us{0.0f};
        float    bandit_reward{0.0f};
        double   cosine_distance{0.0};
    };

    [[nodiscard]] std::vector<VectorSimilarityMatch> query_similar_states(
        const std::array<float, 4>& target_state,
        uint32_t top_k = 5,
        uint32_t window_limit = 1000) const {
        std::vector<VectorSimilarityMatch> out;
        if (top_k == 0 || window_limit == 0) return out;

        double norm_sq = 0.0;
        for (const float v : target_state) {
            if (!std::isfinite(v)) return out;
            norm_sq += static_cast<double>(v) * static_cast<double>(v);
        }
        if (norm_sq <= 0.0) return out;

        #if OCTULIP_HAS_DUCKDB_C_API
        try {
            std::scoped_lock db_lock(db_mutex_);
            if (!db_) return out;
            duckdb_connection qcon = nullptr;
            if (duckdb_connect(db_, &qcon) == DuckDBError) return out;

            struct ConnectionGuard {
                duckdb_connection& con;
                explicit ConnectionGuard(duckdb_connection& c) noexcept : con(c) {}
                ~ConnectionGuard() {
                    if (con) {
                        duckdb_disconnect(&con);
                        con = nullptr;
                    }
                }
                ConnectionGuard(const ConnectionGuard&) = delete;
                ConnectionGuard& operator=(const ConnectionGuard&) = delete;
                ConnectionGuard(ConnectionGuard&&) = delete;
                ConnectionGuard& operator=(ConnectionGuard&&) = delete;
            };
            const ConnectionGuard qguard{qcon};

            const bool vss_ready = vss_hnsw_ready_.load(std::memory_order_acquire);
            const std::string sql = vss_ready
                ? std::format(
                    "SELECT ts_ns, bandit_arm, p99_latency_us, bandit_reward, "
                    "       array_cosine_distance(state_vec, [{:.9g}, {:.9g}, {:.9g}, {:.9g}]::FLOAT[4]) AS dist "
                    "FROM ram_perf_vectors "
                    "ORDER BY array_cosine_distance(state_vec, [{:.9g}, {:.9g}, {:.9g}, {:.9g}]::FLOAT[4]) ASC "
                    "LIMIT {};",
                    target_state[0], target_state[1], target_state[2], target_state[3],
                    target_state[0], target_state[1], target_state[2], target_state[3],
                    top_k)
                : std::format(
                    "SELECT ts_ns, bandit_arm, p99_latency_us, bandit_reward, dist "
                    "FROM ("
                    "  SELECT ts_ns, bandit_arm, p99_latency_us, bandit_reward, "
                    "         array_cosine_distance("
                    "           [CAST(p99_latency_us AS FLOAT), "
                    "            CAST(COALESCE(CAST(ram_active_bytes AS DOUBLE) / NULLIF(ram_capacity_bytes, 0), 0.0) AS FLOAT), "
                    "            CAST(sentinel_isolations AS FLOAT), "
                    "            CAST(bandit_reward AS FLOAT)]::FLOAT[4], "
                    "           [{:.9g}, {:.9g}, {:.9g}, {:.9g}]::FLOAT[4]"
                    "         ) AS dist "
                    "  FROM ("
                    "    SELECT ts_ns, bandit_arm, p99_latency_us, ram_active_bytes, ram_capacity_bytes, "
                    "           sentinel_isolations, bandit_reward "
                    "    FROM ram_perf_telemetry ORDER BY ts_ns DESC LIMIT {}"
                    "  )"
                    ") "
                    "WHERE NOT isnan(dist) "
                    "ORDER BY dist ASC, ts_ns DESC LIMIT {};",
                    target_state[0], target_state[1], target_state[2], target_state[3],
                    window_limit, top_k);

            duckdb_result res{};
            struct ResultGuard {
                duckdb_result& result;
                explicit ResultGuard(duckdb_result& r) noexcept : result(r) {}
                ~ResultGuard() { duckdb_destroy_result(&result); }
                ResultGuard(const ResultGuard&) = delete;
                ResultGuard& operator=(const ResultGuard&) = delete;
                ResultGuard(ResultGuard&&) = delete;
                ResultGuard& operator=(ResultGuard&&) = delete;
            };
            const ResultGuard rguard{res};
            if (duckdb_query(qcon, sql.c_str(), &res) == DuckDBSuccess) {
                const idx_t rows = duckdb_row_count(&res);
                out.reserve(static_cast<size_t>(rows));
                for (idx_t r = 0; r < rows; ++r) {
                    out.push_back(VectorSimilarityMatch{
                        .timestamp_ns    = duckdb_value_uint64(&res, 0, r),
                        .bandit_arm      = duckdb_value_int32(&res, 1, r),
                        .p99_latency_us  = duckdb_value_float(&res, 2, r),
                        .bandit_reward   = duckdb_value_float(&res, 3, r),
                        .cosine_distance = duckdb_value_double(&res, 4, r),
                    });
                }
            }
        } catch (const std::bad_alloc&) {
            return out;
        } catch (const std::format_error&) {
            return out;
        }
        #else
        (void)target_state;
        (void)top_k;
        (void)window_limit;
        #endif
        return out;
    }

    private:
    [[nodiscard]] static bool is_valid_memory_unit(std::string_view suffix) noexcept {
        if (suffix.empty() || suffix.size() > 3) return false;
        std::array<char, 3> unit{};
        for (size_t j = 0; j < suffix.size(); ++j) {
            char c = suffix[j];
            if (c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 'a' + 'A');
            } else if (!(c >= 'A' && c <= 'Z')) {
                return false;
            }
            unit[j] = c;
        }
        const std::string_view u(unit.data(), suffix.size());
        return u == "B" || u == "K" || u == "KB" || u == "M" || u == "MB" ||
               u == "G" || u == "GB" || u == "T" || u == "TB" ||
               u == "P" || u == "PB" || u == "KIB" || u == "MIB" ||
               u == "GIB" || u == "TIB" || u == "PIB";
    }

    [[nodiscard]] static bool is_valid_memory_limit(std::string_view limit) noexcept {
        if (limit.empty() || limit.size() > 32) return false;
        size_t i = 0;
        bool has_digits = false;
        while (i < limit.size() && limit[i] >= '0' && limit[i] <= '9') {
            has_digits = true;
            ++i;
        }
        if (!has_digits) return false;
        if (i < limit.size() && limit[i] == '.') {
            ++i;
            bool has_fraction = false;
            while (i < limit.size() && limit[i] >= '0' && limit[i] <= '9') {
                has_fraction = true;
                ++i;
            }
            if (!has_fraction) return false;
        }
        if (i == limit.size()) return true;
        return is_valid_memory_unit(limit.substr(i));
    }

    void close_db_synchronized() noexcept {
        std::scoped_lock db_lock(db_mutex_);
        close_db_locked();
    }

    void close_db_locked() noexcept {
        vss_hnsw_ready_.store(false, std::memory_order_release);
        #if OCTULIP_HAS_DUCKDB_C_API
        #if OCTULIP_DUCKDB_HAS_ARROW_C_API
        if (arrow_converted_schema_) {
            duckdb_destroy_arrow_converted_schema(&arrow_converted_schema_);
            arrow_converted_schema_ = nullptr;
        }
        #endif
        if (appender_) {
            duckdb_appender_flush(appender_);
            duckdb_appender_destroy(&appender_);
            appender_ = nullptr;
        }
        if (con_) { duckdb_disconnect(&con_); con_ = nullptr; }
        if (db_)  { duckdb_close(&db_);       db_  = nullptr; }
        #endif
    }

    void pin_cold_thread() const noexcept {
        #if defined(_WIN32)
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        if (cfg_.cold_core_id >= 0 && cfg_.cold_core_id < 64) {
            ::SetThreadAffinityMask(::GetCurrentThread(), 1ULL << cfg_.cold_core_id);
        }
        #elif defined(__linux__)
        if (cfg_.cold_core_id >= 0 && cfg_.cold_core_id < CPU_SETSIZE) {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cfg_.cold_core_id, &set);
            pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &set);
        }
        #endif
    }

    #if OCTULIP_HAS_DUCKDB_C_API
    [[nodiscard]] bool append_sample_row(const TelemetrySample& s) noexcept {
        return duckdb_append_uint64(appender_, s.timestamp_ns) == DuckDBSuccess &&
               duckdb_append_uint64(appender_, s.tasks_executed) == DuckDBSuccess &&
               duckdb_append_uint64(appender_, s.tasks_stolen) == DuckDBSuccess &&
               duckdb_append_uint64(appender_, s.failed_steals) == DuckDBSuccess &&
               duckdb_append_uint64(appender_, s.supervisor_active_bytes) == DuckDBSuccess &&
               duckdb_append_uint64(appender_, s.supervisor_capacity_bytes) == DuckDBSuccess &&
               duckdb_append_uint16(appender_, s.alloc_misses) == DuckDBSuccess &&
               duckdb_append_uint16(appender_, s.sentinel_isolations) == DuckDBSuccess &&
               duckdb_append_int32(appender_,  s.bandit_arm) == DuckDBSuccess &&
               duckdb_append_float(appender_,  s.p99_latency_us) == DuckDBSuccess &&
               duckdb_append_float(appender_,  s.bandit_reward) == DuckDBSuccess &&
               duckdb_appender_end_row(appender_) == DuckDBSuccess;
    }

    void flush_vss_vectors(const std::vector<TelemetrySample>& batch) {
        if (!vss_hnsw_ready_.load(std::memory_order_acquire) || !con_) {
            return;
        }
        std::string values;
        for (const auto& s : batch) {
            const float ram_util = (s.supervisor_capacity_bytes > 0)
                ? static_cast<float>(static_cast<double>(s.supervisor_active_bytes) /
                                     static_cast<double>(s.supervisor_capacity_bytes))
                : 0.0f;
            const auto isol = static_cast<float>(s.sentinel_isolations);
            if (const double norm_sq =
                    static_cast<double>(s.p99_latency_us) * static_cast<double>(s.p99_latency_us) +
                    static_cast<double>(ram_util) * static_cast<double>(ram_util) +
                    static_cast<double>(isol) * static_cast<double>(isol) +
                    static_cast<double>(s.bandit_reward) * static_cast<double>(s.bandit_reward);
                !std::isfinite(norm_sq) || norm_sq <= 0.0) {
                continue;
            }
            if (!values.empty()) values += ',';
            values += std::format(
                "({}, {}, {:.9g}, {:.9g}, [{:.9g}, {:.9g}, {:.9g}, {:.9g}]::FLOAT[4])",
                s.timestamp_ns, s.bandit_arm, s.p99_latency_us, s.bandit_reward,
                s.p99_latency_us, ram_util, isol, s.bandit_reward);
        }
        if (values.empty()) {
            return;
        }
        const std::string sql = std::format("INSERT INTO ram_perf_vectors VALUES {};", values);
        duckdb_result vres{};
        if (duckdb_query(con_, sql.c_str(), &vres) != DuckDBSuccess) {
            failed_flushes_.fetch_add(1, std::memory_order_relaxed);
        }
        duckdb_destroy_result(&vres);
    }
    #endif

    void flush_batch(const std::vector<TelemetrySample>& batch) noexcept {
        if (batch.empty()) return;
        #if OCTULIP_HAS_DUCKDB_C_API
        try {
            std::scoped_lock db_lock(db_mutex_);
            if (!appender_) return;
            #if OCTULIP_DUCKDB_HAS_ARROW_C_API
            if (cfg_.use_arrow_batch && arrow_converted_schema_) {
                const std::size_t vec_cap = std::max<std::size_t>(1, static_cast<std::size_t>(duckdb_vector_size()));
                for (std::size_t off = 0; off < batch.size(); off += vec_cap) {
                    const std::size_t chunk_len = std::min(vec_cap, batch.size() - off);
                    telemetry::arrow::ScopedArrowArray arr;
                    if (!telemetry::arrow::export_storage_samples_into(
                            std::span<const TelemetrySample>(batch.data() + off, chunk_len),
                            arrow_pool_,
                            arr.raw())) {
                        failed_flushes_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    duckdb_data_chunk chunk = nullptr;
                    // DuckDB takes ownership of the ArrowArray data on call; release only if callback remains.
                    duckdb_error_data err = duckdb_data_chunk_from_arrow(
                        con_, arr.raw(), arrow_converted_schema_, &chunk);
                    if (err != nullptr) {
                        duckdb_destroy_error_data(&err);
                        arr.reset();
                        failed_flushes_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    (void)arr.release_ownership();
                    const duckdb_state st = duckdb_append_data_chunk(appender_, chunk);
                    duckdb_destroy_data_chunk(&chunk);
                    if (st != DuckDBSuccess) {
                        failed_flushes_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                }
            } else
            #endif
            {
                for (const auto& s : batch) {
                    if (!append_sample_row(s)) {
                        failed_flushes_.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                }
            }
            if (duckdb_appender_flush(appender_) != DuckDBSuccess) {
                failed_flushes_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            std::atomic_ref<uint64_t>(persisted_samples_).fetch_add(batch.size(), std::memory_order_relaxed);
            flush_vss_vectors(batch);
        } catch (...) {
            failed_flushes_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        #endif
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

    mutable std::mutex control_mutex_;
    mutable std::mutex db_mutex_;
    DuckDBBridgeConfig cfg_;
    SpscRing<TelemetrySample> ring_;
    std::jthread io_thread_;
    uint32_t running_{0};
    uint64_t persisted_samples_{0};
    uint64_t dropped_samples_{0};
    std::atomic<uint64_t> failed_flushes_{0};
    std::atomic<bool> vss_hnsw_ready_{false};

    #if OCTULIP_HAS_DUCKDB_C_API
    #if OCTULIP_DUCKDB_HAS_ARROW_C_API
    // Declared BEFORE db_/appender_ so it strictly outlives DuckDB consumers.
    telemetry::arrow::ReusableRamPerfStorage arrow_pool_{};
    #endif
    duckdb_database   db_{nullptr};
    duckdb_connection con_{nullptr};
    duckdb_appender   appender_{nullptr};
    #if OCTULIP_DUCKDB_HAS_ARROW_C_API
    duckdb_arrow_converted_schema arrow_converted_schema_{nullptr};
    #endif
    #endif
};

} // namespace octulip::storage
