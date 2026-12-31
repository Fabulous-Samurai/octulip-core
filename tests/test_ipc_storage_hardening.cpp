#include <gtest/gtest.h>

#include "include/ipc/shm_arena.hpp"
#include "include/ipc/shm_seqlock_channel.hpp"
#include "include/ipc/shm_spsc_channel.hpp"
#include "protocol/reorder_buffer.hpp"
#include "storage/async_db_pump.hpp"
#include "storage/duckdb_telemetry_bridge.hpp"
#include "storage/record_sink.hpp"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB) && OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB && \
    __has_include("storage/hybrid_engine.hpp")
#define OCTULIP_HAS_HYBRID_STUB 1
#include "storage/hybrid_engine.hpp"
#else
#define OCTULIP_HAS_HYBRID_STUB 0
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

struct alignas(8) TestPayload56 {
    uint64_t seq{0};
    uint64_t w[6]{};
};
static_assert(sizeof(TestPayload56) == 56);

std::string unique_shm_name(const char* prefix) {
    static std::atomic<uint64_t> counter{0};
    const auto ts{std::chrono::steady_clock::now().time_since_epoch().count()};
    return std::string(prefix) + "_" + std::to_string(ts) + "_" +
           std::to_string(counter.fetch_add(1, std::memory_order_relaxed));
}

std::string temp_db_path(const char* tag) {
    static std::atomic<uint64_t> counter{0};
    const auto dir{std::filesystem::temp_directory_path()};
    return (dir / (std::string("octulip_cov_") + tag + "_" +
                   std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + ".duckdb"))
        .generic_string();
}

} // namespace

TEST(IpcStorageHardening, ShmArenaErrorPathsAndMoveSemantics) {
    using octulip::ipc::ShmArena;
    using octulip::ipc::ShmMode;

    // Runtime FNV-1a64 helpers
    volatile uint64_t seed{0xcbf29ce484222325ULL};
    EXPECT_NE(octulip::ipc::fnv1a64_mix(seed, 0x1122334455667788ULL), seed);
    volatile const char* sample_sv{"OCTULIP_TEST_HASH"};
    EXPECT_NE(octulip::ipc::fnv1a64_str(const_cast<const char*>(sample_sv)), 0ULL);

    // Sanitize helper covers empty, valid, and special characters.
    EXPECT_FALSE(octulip::ipc::detail::sanitize_shm_name("").empty());
    EXPECT_NE(octulip::ipc::detail::sanitize_shm_name("/a:b*c?").find('_'), std::string::npos);

    ShmArena owner;
    EXPECT_FALSE(owner.is_open());
    EXPECT_EQ(owner.payload_data(), nullptr);
    EXPECT_EQ(owner.payload_data_const(), nullptr);
    EXPECT_EQ(owner.header(), nullptr);

    // Invalid payload sizes
    EXPECT_FALSE(owner.open("oct_bad_zero", 0, 1, ShmMode::OwnerCreate));
    EXPECT_FALSE(owner.open("oct_bad_max", std::numeric_limits<std::size_t>::max(), 1, ShmMode::OwnerCreate));

    const auto name{unique_shm_name("oct_shm_h")};
    // Attach before create fails cleanly.
    ShmArena missing;
    EXPECT_FALSE(missing.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));
    EXPECT_FALSE(missing.open(name, 256, 0x1234ULL, ShmMode::AttachReadWrite, false));

    ASSERT_TRUE(owner.open(name, 256, 0x1234ULL, ShmMode::OwnerCreate, true));
    EXPECT_TRUE(owner.is_open());
    EXPECT_FALSE(owner.is_readonly());
    EXPECT_EQ(owner.mode(), ShmMode::OwnerCreate);
    EXPECT_EQ(owner.payload_size(), 256u);
    ASSERT_NE(owner.header(), nullptr);

    // Duplicate OwnerCreate must fail.
    ShmArena dup;
    EXPECT_FALSE(dup.open(name, 256, 0x1234ULL, ShmMode::OwnerCreate, true));

    // Attach before mark_ready() must fail.
    ShmArena early_att;
    EXPECT_FALSE(early_att.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));

    owner.mark_ready();
    owner.touch_heartbeat(4242ULL);

    // Move ctor and move assignment (self + replacing open arena)
    ShmArena moved{std::move(owner)};
    EXPECT_FALSE(owner.is_open());
    EXPECT_TRUE(moved.is_open());

    const auto name2{unique_shm_name("oct_shm_h2")};
    ShmArena other;
    ASSERT_TRUE(other.open(name2, 128, 0x5678ULL, ShmMode::OwnerCreate, true));
    other = std::move(moved);
    EXPECT_TRUE(other.is_open());
    EXPECT_EQ(other.payload_size(), 256u);

    // Read-only attach checks
    ShmArena ro;
    ASSERT_TRUE(ro.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));
    EXPECT_TRUE(ro.is_readonly());
    EXPECT_EQ(ro.payload_data(), nullptr);
    EXPECT_NE(ro.payload_data_const(), nullptr);
    EXPECT_EQ(ro.header()->heartbeat_ns.load(std::memory_order_acquire), 4242ULL);

    // Corrupted header rejections via RW attach
    ShmArena rw;
    ASSERT_TRUE(rw.open(name, 256, 0x1234ULL, ShmMode::AttachReadWrite, false));
    ShmArena bad_attach;
    EXPECT_FALSE(bad_attach.open(name, 512, 0x1234ULL, ShmMode::AttachReadOnly, false));
    EXPECT_TRUE(ro.is_owner_alive(4500ULL, 500ULL));
    EXPECT_FALSE(ro.is_owner_alive(6000ULL, 500ULL));
    EXPECT_TRUE(ro.is_owner_alive(1000ULL, 500ULL));
    EXPECT_FALSE(bad_attach.is_owner_alive(1000ULL, 500ULL));
    EXPECT_FALSE(bad_attach.open(name, 256, 0x9999ULL, ShmMode::AttachReadOnly, false));

    auto* hdr{const_cast<octulip::ipc::ShmHeader*>(rw.header())};
    const auto orig_ver{hdr->version};
    hdr->version = 999u;
    EXPECT_FALSE(bad_attach.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));
    hdr->version = orig_ver;

    const auto orig_magic{hdr->magic};
    hdr->magic = 0xDEADBEEFULL;
    EXPECT_FALSE(bad_attach.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));
    hdr->magic = orig_magic;

    const auto orig_hb{hdr->header_bytes};
    hdr->header_bytes = 8u;
    EXPECT_FALSE(bad_attach.open(name, 256, 0x1234ULL, ShmMode::AttachReadOnly, false));
    hdr->header_bytes = orig_hb;
}

TEST(IpcStorageHardening, ShmChannelsUnopenedBackpressureAndStress) {
    using SeqCh = octulip::ipc::ShmSeqlockChannel<TestPayload56>;
    using RingCh = octulip::ipc::ShmSpscChannel<uint64_t, 8>;

    SeqCh seq_unopened;
    TestPayload56 out_p{};
    EXPECT_FALSE(seq_unopened.try_read(out_p));
    EXPECT_FALSE(seq_unopened.try_read_bounded(out_p, 8));
    EXPECT_EQ(seq_unopened.read().seq, 0u);
    EXPECT_EQ(seq_unopened.sequence(), 0u);

    const auto seq_name{unique_shm_name("oct_seq_h")};
    SeqCh seq_pub;
    ASSERT_TRUE(seq_pub.create(seq_name));
    SeqCh seq_dup;
    EXPECT_FALSE(seq_dup.create(seq_name)); // collision path
    SeqCh seq_sub;
    ASSERT_TRUE(seq_sub.attach_readonly(seq_name));
    EXPECT_FALSE(seq_sub.try_read_bounded(out_p, 0)); // 0 spins -> false

    std::atomic<bool> stop{false};
    std::thread reader([&]() {
        TestPayload56 snap{};
        while (!stop.load(std::memory_order_acquire)) {
            if (seq_sub.try_read_bounded(snap, 64)) {
                const uint64_t expected_w = (snap.seq == 0ULL) ? 0ULL : (snap.seq * 3ULL + 7ULL);
                for (uint64_t w : snap.w) {
                    EXPECT_EQ(w, expected_w);
                }
            }
        }
        const auto final_snap{seq_sub.read()};
        for (uint64_t w : final_snap.w) {
            EXPECT_EQ(w, final_snap.seq * 3ULL + 7ULL);
        }
    });
    for (uint64_t i{1}; i <= 500; ++i) {
        TestPayload56 p{};
        p.seq = i;
        for (auto& w : p.w) w = i * 3ULL + 7ULL;
        seq_pub.publish(p);
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    EXPECT_GE(seq_sub.sequence(), 1000u);

    // SPSC unopened & full/empty/multi-wrap
    RingCh ring_unopened;
    uint64_t rv{0};
    EXPECT_FALSE(ring_unopened.try_push(1));
    EXPECT_FALSE(ring_unopened.try_pop(rv));
    EXPECT_EQ(ring_unopened.size_approx(), 0u);

    const auto ring_name{unique_shm_name("oct_ring_h")};
    RingCh prod;
    ASSERT_TRUE(prod.create(ring_name));
    RingCh cons;
    ASSERT_TRUE(cons.attach(ring_name));
    EXPECT_EQ(RingCh::capacity(), 8u);
    EXPECT_FALSE(cons.try_pop(rv));
    for (uint64_t i{0}; i < 8; ++i) {
        EXPECT_TRUE(prod.try_push(i));
    }
    EXPECT_FALSE(prod.try_push(999));
    EXPECT_EQ(cons.size_approx(), 8u);
    for (uint64_t i{0}; i < 8; ++i) {
        EXPECT_TRUE(cons.try_pop(rv));
        EXPECT_EQ(rv, i);
    }
    // Multi-wrap concurrent stress
    std::thread p_t([&]() {
        for (uint64_t i{1}; i <= 200; ++i) {
            while (!prod.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });
    for (uint64_t i{1}; i <= 200; ++i) {
        while (!cons.try_pop(rv)) {
            std::this_thread::yield();
        }
        EXPECT_EQ(rv, i);
    }
    p_t.join();

    // Concurrent ShmSeqlockChannel contention for try_read / try_read_bounded pause paths
    std::atomic<bool> stop_seq{false};
    std::thread seq_writer([&]() {
        uint64_t k{501};
        while (!stop_seq.load(std::memory_order_relaxed)) {
            TestPayload56 p{};
            p.seq = k;
            for (auto& w : p.w) w = k * 3ULL + 7ULL;
            seq_pub.publish(p);
            ++k;
        }
    });
    for (int i{0}; i < 2000; ++i) {
        TestPayload56 snap{};
        if (seq_sub.try_read(snap)) {
            for (const uint64_t w : snap.w) {
                EXPECT_EQ(w, snap.seq * 3ULL + 7ULL);
            }
        }
        if (seq_sub.try_read_bounded(snap, 128)) {
            for (const uint64_t w : snap.w) {
                EXPECT_EQ(w, snap.seq * 3ULL + 7ULL);
            }
        }
    }
    stop_seq.store(true, std::memory_order_release);
    seq_writer.join();
}

TEST(IpcStorageHardening, DuckDbMemoryLimitsVssAndQueries) {
    using octulip::storage::DuckDBBridgeConfig;
    using octulip::storage::DuckDBTelemetryBridge;
    using octulip::storage::TelemetrySample;

    // Invalid memory limits (exercises is_valid_memory_limit & is_valid_memory_unit)
    const std::array<const char*, 9> bad_limits{
        "", "123456789012345678901234567890123", "abc", "1.",
        "64xyz", "64$b", "64abcd", "64.x", "1024zz"};
    for (const char* lim : bad_limits) {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.memory_limit = lim;
        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_FALSE(bridge.start()) << "Should reject memory_limit=" << lim;
    }

    // Direct SpscRing edge capacities
    {
        octulip::storage::SpscRing<uint64_t> r0(0);
        uint64_t tmp{0};
        EXPECT_FALSE(r0.pop(tmp));
        EXPECT_TRUE(r0.empty());
        octulip::storage::SpscRing<uint64_t> rovf(std::numeric_limits<std::size_t>::max());
        EXPECT_TRUE(rovf.empty());
    }

    // Valid memory unit suffixes (uppercase, lowercase, decimal)
    const std::array<const char*, 12> good_limits{
        "64MB", "64mb", "1.5GB", "128MiB", "256KB", "64KiB",
        "1GB", "1048576B", "1024K", "64M", "1GiB", "1TB"};
    for (const char* lim : good_limits) {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.memory_limit = lim;
        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_TRUE(bridge.start()) << "Should accept memory_limit=" << lim;
        // Double start/stop idempotence
        EXPECT_TRUE(bridge.start());
        bridge.stop();
        bridge.stop();
    }
    // Plain integer passes syntax check (unitless) but DuckDB rejects it at runtime.
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.memory_limit = "1048576";
        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_FALSE(bridge.start());
    }

    // Invalid DB path inside nonexistent directory
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = "__octulip_no_such_dir_cov__/bad/file.duckdb";
        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_FALSE(bridge.start());
    }

    // Pre-start queries and ring overflow conservation
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.enable_vss_hnsw = true;
        cfg.flush_batch_size = 16;
        cfg.idle_sleep_ms = 5;
        cfg.ring_capacity = 64;
        DuckDBTelemetryBridge bridge(cfg);

        EXPECT_FALSE(bridge.query_recent_summary(10).ok);
        EXPECT_TRUE(bridge.query_similar_states({1.0f, 0.5f, 0.1f, 0.9f}, 0, 10).empty());
        EXPECT_TRUE(bridge.query_similar_states({1.0f, 0.5f, 0.1f, 0.9f}, 5, 0).empty());
        EXPECT_TRUE(bridge.query_similar_states({0.0f, 0.0f, 0.0f, 0.0f}, 5, 10).empty());
        EXPECT_TRUE(bridge.query_similar_states({std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f, 0.0f}, 5, 10).empty());
        EXPECT_TRUE(bridge.query_similar_states({1.0f, 0.5f, 0.1f, 0.9f}, 5, 10).empty());

        // Overflow ring before start() to hit dropped_samples_ branch
        TelemetrySample s{};
        constexpr int kOverflowCount{96};
        for (int i{0}; i < kOverflowCount; ++i) {
            s.timestamp_ns = static_cast<uint64_t>(i + 1);
            s.supervisor_active_bytes = 100;
            s.supervisor_capacity_bytes = (i % 4 == 0) ? 0 : 1000;
            s.p99_latency_us = (i % 5 == 0) ? 0.0f : static_cast<float>(i);
            s.bandit_reward = (i % 7 == 0) ? std::numeric_limits<float>::quiet_NaN() : 0.8f;
            (void)bridge.push_sample(s);
        }
        EXPECT_GT(bridge.dropped_count(), 0u);

        ASSERT_TRUE(bridge.start());
        std::this_thread::sleep_for(60ms);

        // Push clean non-zero samples and let worker flush
        for (uint64_t i{0}; i < 8; ++i) {
            TelemetrySample clean{};
            clean.timestamp_ns = 10000ULL + i;
            clean.tasks_executed = 100 + i;
            clean.supervisor_active_bytes = 512;
            clean.supervisor_capacity_bytes = 1024;
            clean.sentinel_isolations = static_cast<uint16_t>(i % 2);
            clean.bandit_arm = static_cast<int32_t>(i % 4);
            clean.p99_latency_us = 1.5f + static_cast<float>(i) * 0.25f;
            clean.bandit_reward = 0.9f;
            EXPECT_TRUE(bridge.push_sample(clean));
        }
        std::this_thread::sleep_for(80ms);

        const auto sum0{bridge.query_recent_summary(0)};
        EXPECT_EQ(sum0.sample_count, 0u);
        const auto sum{bridge.query_recent_summary(50)};
        EXPECT_TRUE(sum.ok);
        EXPECT_GT(sum.sample_count, 0u);

        const auto matches{bridge.query_similar_states({2.0f, 0.5f, 0.0f, 0.9f}, 3, 200)};
        EXPECT_FALSE(matches.empty());

        // Zero-norm/NaN-only batch exercises flush_vss_vectors empty-values early return
        for (uint64_t i{0}; i < 4; ++i) {
            TelemetrySample z{};
            z.timestamp_ns = 20000ULL + i;
            z.supervisor_active_bytes = 0;
            z.supervisor_capacity_bytes = 0;
            z.p99_latency_us = 0.0f;
            z.bandit_reward = 0.0f;
            EXPECT_TRUE(bridge.push_sample(z));
        }
        std::this_thread::sleep_for(50ms);

        bridge.stop();
        EXPECT_EQ(bridge.persisted_count() + bridge.dropped_count(),
                  static_cast<uint64_t>(kOverflowCount) + 12u);
    }

    // File-backed DuckDB persistence sanity
    {
        const auto path{temp_db_path("persist")};
        std::error_code ec;
        std::filesystem::remove(path, ec);
        DuckDBBridgeConfig cfg{};
        cfg.db_path = path;
        cfg.flush_batch_size = 4;
        cfg.idle_sleep_ms = 5;
        DuckDBTelemetryBridge bridge(cfg);
        if (bridge.start()) {
            TelemetrySample s{};
            s.timestamp_ns = 777;
            s.p99_latency_us = 0.5f;
            s.bandit_reward = 1.0f;
            s.supervisor_active_bytes = 100;
            s.supervisor_capacity_bytes = 200;
            EXPECT_TRUE(bridge.push_sample(s));
            std::this_thread::sleep_for(30ms);
            bridge.stop();
        }
        std::filesystem::remove(path, ec);
    }
}

#if OCTULIP_HAS_HYBRID_STUB
TEST(IpcStorageHardening, HybridEngineIngestQueriesAndContention) {
    octulip::storage::HybridDatabaseEngine engine;

    auto make_cell = [](uint32_t seq) {
        octulip::security::SecureCacheCell cell{};
        cell.header.sequence_id = seq;
        return cell;
    };

    // Out-of-window (0), valid in-order, out-of-order, duplicate
    EXPECT_FALSE(engine.ingest_record(make_cell(0)));
    EXPECT_TRUE(engine.ingest_record(make_cell(2)));
    EXPECT_TRUE(engine.ingest_record(make_cell(1)));
    EXPECT_FALSE(engine.ingest_record(make_cell(1)));
    EXPECT_FALSE(engine.ingest_record(make_cell(100)));

    // Analytical vs point queries
    const auto r_count{engine.execute_query("SELECT COUNT(*) FROM t")};
    EXPECT_TRUE(r_count.routed_to_duckdb);
    EXPECT_GT(r_count.rows_affected, 0u);
    EXPECT_TRUE(engine.execute_query("SELECT AVG(x) FROM t").routed_to_duckdb);
    EXPECT_TRUE(engine.execute_query("SELECT SUM(x) FROM t").routed_to_duckdb);
    EXPECT_TRUE(engine.execute_query("SELECT k FROM t GROUP BY k").routed_to_duckdb);
    const auto r_pt{engine.execute_query("SELECT x FROM t WHERE id = 1")};
    EXPECT_FALSE(r_pt.routed_to_duckdb);
    EXPECT_EQ(r_pt.rows_affected, 1u);
    EXPECT_EQ(engine.get_reads(), 5u);
    EXPECT_GE(engine.get_writes(), 2u);

    // Concurrent SpinGuard contention
    std::vector<std::thread> threads;
    for (int t{0}; t < 4; ++t) {
        threads.emplace_back([&, t]() {
            for (uint32_t i{3}; i <= 40; ++i) {
                (void)engine.ingest_record(make_cell(i + static_cast<uint32_t>(t % 2)));
            }
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_GT(engine.get_writes(), 2u);
}
#endif

TEST(IpcStorageHardening, RecordSinkAndAsyncDbPumpDrain) {
    using octulip::protocol::ReorderBuffer;
    using octulip::security::SecureCacheCell;
    using octulip::storage::AsyncDBPump;
    using octulip::storage::DefaultSqlDispatchSink;
    using octulip::storage::IRecordSink;
    using octulip::storage::ISqlSink;
    using octulip::storage::NullRecordSink;

    struct RecordingSink final : IRecordSink {
        std::mutex mu{};
        std::vector<uint32_t> sequences{};

        [[nodiscard]] bool ingest_record(const SecureCacheCell& cell) noexcept override {
            try {
                std::scoped_lock lock{mu};
                sequences.push_back(cell.header.sequence_id);
                return true;
            } catch (...) {
                return false;
            }
        }
    };

    // NullRecordSink accepts cells without side effects.
    NullRecordSink null_sink;
    IRecordSink& null_iface{null_sink};
    SecureCacheCell sample_cell{};
    sample_cell.header.sequence_id = 7u;
    EXPECT_TRUE(null_iface.ingest_record(sample_cell));

    // DefaultSqlDispatchSink routes analytical vs point queries deterministically.
    DefaultSqlDispatchSink sql_sink;
    ISqlSink& sql_iface{sql_sink};
    const auto olap{sql_iface.execute_query("SELECT COUNT(*), AVG(x) FROM telemetry GROUP BY pool")};
    EXPECT_TRUE(olap.routed_to_duckdb);
    EXPECT_EQ(olap.rows_affected, 50000u);
    const auto oltp{sql_iface.execute_query("INSERT INTO telemetry VALUES (1)")};
    EXPECT_FALSE(oltp.routed_to_duckdb);
    EXPECT_EQ(oltp.rows_affected, 1u);
    const auto empty_sql{sql_iface.execute_query("")};
    EXPECT_FALSE(empty_sql.routed_to_duckdb);
    EXPECT_EQ(empty_sql.rows_affected, 1u);

    // AsyncDBPump drains out-of-order ReorderBuffer<64> arrivals in strict sequence order.
    RecordingSink sink;
    auto rb{std::make_unique<ReorderBuffer<64>>()};
    AsyncDBPump pump{sink, *rb};

    auto make_cell = [](uint32_t seq) {
        SecureCacheCell cell{};
        cell.header.sequence_id = seq;
        return cell;
    };

    EXPECT_TRUE(rb->receive_packet(make_cell(3u)));
    EXPECT_TRUE(rb->receive_packet(make_cell(2u)));
    EXPECT_TRUE(rb->receive_packet(make_cell(5u)));
    pump.start();
    EXPECT_TRUE(rb->receive_packet(make_cell(1u)));
    EXPECT_TRUE(rb->receive_packet(make_cell(4u)));
    pump.stop();

    const std::vector<uint32_t> expected{1u, 2u, 3u, 4u, 5u};
    std::scoped_lock lock{sink.mu};
    EXPECT_EQ(sink.sequences, expected);
}

TEST(IpcStorageHardening, ReorderBufferUint32MaxLinearBoundAndStaleRace) {
    using octulip::protocol::ReorderBuffer;
    using octulip::security::SecureCacheCell;

    auto make_cell = [](uint32_t seq) {
        SecureCacheCell cell{};
        cell.header.sequence_id = seq;
        return cell;
    };

    // 1. Default start at expected == 1 rejects seq == 0 and seq == UINT32_MAX.
    {
        ReorderBuffer<16> rb;
        EXPECT_EQ(rb.get_expected_seq(), 1u);
        EXPECT_FALSE(rb.receive_packet(make_cell(0u)));
        EXPECT_FALSE(rb.receive_packet(make_cell(std::numeric_limits<uint32_t>::max())));
    }

    // 2. Near UINT32_MAX: expected + WINDOW_SIZE must NOT overflow uint32_t,
    //    and expected_seq_ must stop at UINT32_MAX without wrapping to 0.
    {
        constexpr uint32_t kMaxSeq{std::numeric_limits<uint32_t>::max()};
        ReorderBuffer<16> rb(kMaxSeq - 4u);
        EXPECT_EQ(rb.get_expected_seq(), kMaxSeq - 4u);

        // Stale and terminal boundary rejections
        EXPECT_FALSE(rb.receive_packet(make_cell(0u)));
        EXPECT_FALSE(rb.receive_packet(make_cell(kMaxSeq - 5u)));
        EXPECT_FALSE(rb.receive_packet(make_cell(kMaxSeq)));

        // Out-of-order near overflow boundary [UINT32_MAX - 4 .. UINT32_MAX - 1]
        EXPECT_TRUE(rb.receive_packet(make_cell(kMaxSeq - 1u)));
        EXPECT_TRUE(rb.receive_packet(make_cell(kMaxSeq - 2u)));
        EXPECT_TRUE(rb.receive_packet(make_cell(kMaxSeq - 3u)));
        EXPECT_TRUE(rb.receive_packet(make_cell(kMaxSeq - 4u)));

        for (uint32_t s{kMaxSeq - 4u}; s <= kMaxSeq - 1u; ++s) {
            const auto committed{rb.commit_next()};
            ASSERT_TRUE(committed.has_value());
            EXPECT_EQ(committed->header.sequence_id, s);
        }

        // Terminal state: expected_seq_ == UINT32_MAX (never wrapped to 0)
        EXPECT_EQ(rb.get_expected_seq(), kMaxSeq);
        EXPECT_FALSE(rb.commit_next().has_value());
        EXPECT_FALSE(rb.receive_packet(make_cell(kMaxSeq)));
        EXPECT_FALSE(rb.receive_packet(make_cell(0u)));
        EXPECT_FALSE(rb.receive_packet(make_cell(1u)));
        EXPECT_EQ(rb.get_expected_seq(), kMaxSeq);
    }

    // 3. Concurrent stale-slot stress (1 valid producer + 2 stale attackers + 1 consumer)
    {
        constexpr uint32_t kTotal{512u};
        ReorderBuffer<16> rb;
        std::atomic<uint32_t> frontier{0u};
        std::atomic<bool> done{false};

        std::thread producer([&]() {
            for (uint32_t s{1u}; s <= kTotal; ++s) {
                while (!rb.receive_packet(make_cell(s))) {
                    std::this_thread::yield();
                }
                frontier.store(s, std::memory_order_release);
            }
        });

        std::array<std::thread, 2> stale_attackers;
        for (size_t i{0}; i < stale_attackers.size(); ++i) {
            stale_attackers[i] = std::thread([&, i]() {
                uint32_t spin{0};
                while (!done.load(std::memory_order_acquire)) {
                    const uint32_t f{frontier.load(std::memory_order_acquire)};
                    const uint32_t stale_seq = (spin % 3u == 0u)
                        ? 0u
                        : ((spin % 3u == 1u)
                            ? std::numeric_limits<uint32_t>::max()
                            : ((f > static_cast<uint32_t>(i)) ? (f - static_cast<uint32_t>(i)) : 0u));
                    (void)rb.receive_packet(make_cell(stale_seq));
                    ++spin;
                }
            });
        }

        uint32_t expected{1u};
        while (expected <= kTotal) {
            if (const auto pkt = rb.commit_next()) {
                EXPECT_EQ(pkt->header.sequence_id, expected);
                ++expected;
            } else {
                std::this_thread::yield();
            }
        }
        done.store(true, std::memory_order_release);
        producer.join();
        for (auto& t : stale_attackers) {
            t.join();
        }
        EXPECT_EQ(rb.get_expected_seq(), kTotal + 1u);
    }
}

TEST(IpcStorageHardening, ShmSeqlockLayoutHashReadOnlyAndHeartbeatBounds) {
    struct alignas(8) AltPayload64 {
        uint64_t words[8]{};
    };
    struct alignas(64) AlignedPayload56 {
        uint64_t words[7]{};
    };
    static_assert(sizeof(AltPayload64) == 64);
    static_assert(sizeof(AlignedPayload56) == 64);
    static_assert(sizeof(TestPayload56) == 56);

    using Ch56 = octulip::ipc::ShmSeqlockChannel<TestPayload56>;
    using Ch64 = octulip::ipc::ShmSeqlockChannel<AltPayload64>;
    using ChAligned = octulip::ipc::ShmSeqlockChannel<AlignedPayload56>;

    EXPECT_NE(Ch56::kLayoutHash, Ch64::kLayoutHash);
    EXPECT_NE(Ch56::kLayoutHash, ChAligned::kLayoutHash);
    EXPECT_NE(Ch64::kLayoutHash, ChAligned::kLayoutHash);

    const auto name{unique_shm_name("oct_seq_bounds")};
    Ch56 pub;
    ASSERT_TRUE(pub.create(name));

    // Layout-hash mismatch must reject AttachReadOnly even if subscriber type differs.
    Ch64 wrong_size_sub;
    EXPECT_FALSE(wrong_size_sub.attach_readonly(name));
    ChAligned wrong_align_sub;
    EXPECT_FALSE(wrong_align_sub.attach_readonly(name));

    Ch56 sub;
    ASSERT_TRUE(sub.attach_readonly(name));
    EXPECT_TRUE(sub.arena().is_readonly());
    EXPECT_EQ(sub.arena().payload_data(), nullptr);
    EXPECT_NE(sub.arena().payload_data_const(), nullptr);

    // Heartbeat == 0 is always dead, even at now_ns == 0.
    EXPECT_FALSE(sub.arena().is_owner_alive(0ULL, 500ULL));
    EXPECT_FALSE(sub.arena().is_owner_alive(1000ULL, 500ULL));

    // Read-only subscriber cannot forge owner heartbeat or ready flag.
    sub.arena().touch_heartbeat(9999ULL);
    EXPECT_FALSE(sub.arena().is_owner_alive(9999ULL, 500ULL));

    pub.arena().touch_heartbeat(1000ULL);
    EXPECT_TRUE(sub.arena().is_owner_alive(999ULL, 500ULL));   // slight clock skew
    EXPECT_TRUE(sub.arena().is_owner_alive(1000ULL, 500ULL));  // now == hb
    EXPECT_TRUE(sub.arena().is_owner_alive(1500ULL, 500ULL));  // exact boundary (now - hb == max_stale)
    EXPECT_FALSE(sub.arena().is_owner_alive(1501ULL, 500ULL)); // 1 ns past boundary
    EXPECT_TRUE(sub.arena().is_owner_alive(1000ULL, 0ULL));    // zero-tolerance exact match
    EXPECT_FALSE(sub.arena().is_owner_alive(1001ULL, 0ULL));   // zero-tolerance 1 ns past
}
