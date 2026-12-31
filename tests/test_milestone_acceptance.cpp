#include <gtest/gtest.h>

#include "c_api/octulip_c_api.h"
#include "core/chase_lev_deque.h"
#include "include/telemetry/tla_trace.hpp"
#include "protocol/reorder_buffer.hpp"
#include "security/secure_cache_cell.hpp"
#include "storage/async_db_pump.hpp"
#include "storage/record_sink.hpp"
#include "supervisor/memory_supervisor.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

// Compile-time guarantee: standard targets default to zero-overhead TLA tracing.
static_assert(OCTULIP_ENABLE_TLA_TRACE == 0,
              "OCTULIP_ENABLE_TLA_TRACE must default to 0 on standard targets.");
static_assert(octulip::telemetry::get_tla_trace_actor_id() == 1u,
              "No-op get_tla_trace_actor_id() must return 1u at compile time.");

namespace {

struct SqlRoutingCase {
    const char* sql;
    std::int32_t expected_rows;
    std::int32_t expected_duckdb_routed;
};

class AlternatingRejectSink final : public octulip::storage::IRecordSink {
public:
    [[nodiscard]] bool ingest_record(const octulip::security::SecureCacheCell& cell) noexcept override {
        const auto seq{cell.header.sequence_id};
        {
            std::lock_guard<std::mutex> lock{mu_};
            seen_sequences_.push_back(seq);
        }
        seen_count_.fetch_add(1u, std::memory_order_release);
        // Reject odd sequence IDs to confirm AsyncDBPump keeps draining subsequent packets.
        return (seq % 2u) == 0u;
    }

    [[nodiscard]] std::size_t count() const noexcept {
        return seen_count_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::vector<std::uint32_t> snapshot() const {
        std::lock_guard<std::mutex> lock{mu_};
        return seen_sequences_;
    }

private:
    mutable std::mutex mu_{};
    std::vector<std::uint32_t> seen_sequences_{};
    std::atomic<std::size_t> seen_count_{0u};
};

} // namespace

TEST(MilestoneAcceptance, CApiExecuteSqlRoutingParity) {
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));

    OctulipHandle handle{octulip_create()};
    ASSERT_NE(handle, nullptr);

    static constexpr std::array<SqlRoutingCase, 7> kCases{{
        {"SELECT COUNT(*) FROM telemetry", 50000, 1},
        {"SELECT AVG(latency) FROM telemetry", 50000, 1},
        {"SELECT pool_id FROM telemetry GROUP BY pool_id", 50000, 1},
        {"SELECT SUM(bytes) FROM telemetry", 50000, 1},
        {"SELECT * FROM telemetry WHERE id = 1", 1, 0},
        {"INSERT INTO telemetry VALUES (1, 2.0)", 1, 0},
        {"", 1, 0}
    }};

    for (const auto& c : kCases) {
        std::int32_t routed{-1};
        EXPECT_EQ(octulip_execute_sql(handle, c.sql, &routed), c.expected_rows) << "sql=" << c.sql;
        EXPECT_EQ(routed, c.expected_duckdb_routed) << "sql=" << c.sql;
        EXPECT_EQ(octulip_execute_sql(handle, c.sql, nullptr), c.expected_rows) << "sql=" << c.sql;
    }

    std::int32_t untouched_routed{77};
    EXPECT_EQ(octulip_execute_sql(handle, nullptr, &untouched_routed), -1);
    EXPECT_EQ(untouched_routed, 77);
    EXPECT_EQ(octulip_execute_sql(nullptr, "SELECT COUNT(*) FROM telemetry", &untouched_routed), -1);
    EXPECT_EQ(untouched_routed, 77);

    octulip_destroy(handle);
}

TEST(MilestoneAcceptance, RecordSinkAndDefaultSqlSinkDirect) {
    octulip::storage::NullRecordSink null_sink{};
    octulip::storage::IRecordSink& sink_iface{null_sink};

    octulip::security::SecureCacheCell cell{};
    cell.header.sequence_id = 42u;
    EXPECT_TRUE(sink_iface.ingest_record(cell));

    octulip::storage::DefaultSqlDispatchSink sql_sink{};
    octulip::storage::ISqlSink& sql_iface{sql_sink};

    const auto count_res{sql_iface.execute_query("SELECT COUNT(*) FROM t")};
    EXPECT_EQ(count_res.rows_affected, 50000u);
    EXPECT_TRUE(count_res.routed_to_duckdb);

    const auto avg_res{sql_iface.execute_query("SELECT AVG(x) FROM t")};
    EXPECT_EQ(avg_res.rows_affected, 50000u);
    EXPECT_TRUE(avg_res.routed_to_duckdb);

    const auto group_res{sql_iface.execute_query("SELECT k FROM t GROUP BY k")};
    EXPECT_EQ(group_res.rows_affected, 50000u);
    EXPECT_TRUE(group_res.routed_to_duckdb);

    const auto sum_res{sql_iface.execute_query("SELECT SUM(x) FROM t")};
    EXPECT_EQ(sum_res.rows_affected, 50000u);
    EXPECT_TRUE(sum_res.routed_to_duckdb);

    const auto point_res{sql_iface.execute_query("SELECT * FROM t WHERE id = 7")};
    EXPECT_EQ(point_res.rows_affected, 1u);
    EXPECT_FALSE(point_res.routed_to_duckdb);

    const auto empty_res{sql_iface.execute_query("")};
    EXPECT_EQ(empty_res.rows_affected, 1u);
    EXPECT_FALSE(empty_res.routed_to_duckdb);
}

TEST(MilestoneAcceptance, AsyncDbPumpDrainsCleanlyWhenSinkRejectsRecords) {
    AlternatingRejectSink sink{};
    auto rb{std::make_unique<octulip::protocol::ReorderBuffer<64>>()};
    octulip::storage::AsyncDBPump pump{sink, *rb};

    pump.start();

    for (std::uint32_t seq{1u}; seq <= 6u; ++seq) {
        octulip::security::SecureCacheCell pkt{};
        pkt.header.sequence_id = seq;
        ASSERT_TRUE(rb->receive_packet(pkt));
    }

    const auto deadline{std::chrono::steady_clock::now() + std::chrono::seconds(2)};
    while (sink.count() < 6u && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(sink.count(), 6u);

    // Push additional packets immediately before stop() to exercise stop-time drain.
    for (std::uint32_t seq{7u}; seq <= 8u; ++seq) {
        octulip::security::SecureCacheCell pkt{};
        pkt.header.sequence_id = seq;
        ASSERT_TRUE(rb->receive_packet(pkt));
    }

    pump.stop();
    EXPECT_EQ(sink.count(), 8u);

    const auto observed{sink.snapshot()};
    ASSERT_EQ(observed.size(), 8u);
    for (std::size_t i{0u}; i < observed.size(); ++i) {
        EXPECT_EQ(observed[i], static_cast<std::uint32_t>(i + 1u));
    }
}

TEST(MilestoneAcceptance, TlaTraceDefaultsDisabledOnStandardTargets) {
    EXPECT_EQ(OCTULIP_ENABLE_TLA_TRACE, 0);
    octulip::telemetry::set_tla_trace_actor_id(5u);
    EXPECT_EQ(octulip::telemetry::get_tla_trace_actor_id(), 1u);

    octulip::core::ChaseLevDeque dq{16u};
    octulip::core::OctulipTask task{};
    task.task_id = 1u;
    EXPECT_TRUE(dq.push(task));
    octulip::core::OctulipTask popped{};
    EXPECT_TRUE(dq.pop(popped));
    EXPECT_EQ(popped.task_id, 1u);

    auto sup{std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>()};
    EXPECT_TRUE(sup->initialize(2u));
}
