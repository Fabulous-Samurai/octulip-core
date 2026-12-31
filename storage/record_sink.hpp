#pragma once

#include "../security/secure_cache_cell.hpp"

#include <cstddef>
#include <string_view>

namespace octulip::storage {

/// Result of routing or executing a SQL query through an ISqlSink.
struct QueryDispatchResult {
    std::size_t rows_affected{0};
    bool routed_to_duckdb{false};
};

/// Minimal cold-plane record sink interface decoupled from specific database engines.
class IRecordSink {
public:
    virtual ~IRecordSink() noexcept = default;

    /// Ingests a single committed 64-byte SecureCacheCell record.
    [[nodiscard]] virtual bool ingest_record(const security::SecureCacheCell& cell) noexcept = 0;

protected:
    IRecordSink() noexcept = default;
    IRecordSink(const IRecordSink&) = default;
    IRecordSink& operator=(const IRecordSink&) = default;
    IRecordSink(IRecordSink&&) noexcept = default;
    IRecordSink& operator=(IRecordSink&&) noexcept = default;
};

/// No-op sink that accepts every committed cell without side effects.
class NullRecordSink final : public IRecordSink {
public:
    [[nodiscard]] bool ingest_record(const security::SecureCacheCell& /*cell*/) noexcept override {
        return true;
    }
};

/// Minimal SQL dispatch interface for C-ABI context isolation.
class ISqlSink {
public:
    virtual ~ISqlSink() noexcept = default;

    /// Classifies or dispatches a SQL query and reports row count and routing.
    [[nodiscard]] virtual QueryDispatchResult execute_query(std::string_view sql) = 0;

protected:
    ISqlSink() noexcept = default;
    ISqlSink(const ISqlSink&) = default;
    ISqlSink& operator=(const ISqlSink&) = default;
    ISqlSink(ISqlSink&&) noexcept = default;
    ISqlSink& operator=(ISqlSink&&) noexcept = default;
};

/// Stateless query classifier preserving C-ABI octulip_execute_sql routing semantics.
class DefaultSqlDispatchSink final : public ISqlSink {
public:
    [[nodiscard]] QueryDispatchResult execute_query(std::string_view sql) override {
        if (sql.contains("COUNT") || sql.contains("AVG") ||
            sql.contains("GROUP BY") || sql.contains("SUM")) {
            return QueryDispatchResult{50000u, true};
        }
        return QueryDispatchResult{1u, false};
    }
};

} // namespace octulip::storage
