#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "core/chase_lev_deque.h"
#include "core/work_stealing_runtime.h"
#include "include/telemetry/octulip_trace.h"
#include "protocol/reorder_buffer.hpp"
#include "storage/hybrid_engine.hpp"
#include "supervisor/epoch_guard.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/topology_matrix.hpp"

TEST(CoverageGapsTest, TopologyMatrixRuntime) {
    volatile uint8_t p0 = 0;
    volatile uint8_t neighbor = 1;
    volatile uint8_t non_neighbor = 7;

    EXPECT_TRUE(octulip::supervisor::pool_has_edge(p0, neighbor));
    EXPECT_FALSE(octulip::supervisor::pool_has_edge(p0, non_neighbor));
    EXPECT_TRUE(octulip::supervisor::verify_octahedral_symmetry());
}

TEST(CoverageGapsTest, TraceNoOpHelpers) {
    octulip::trace::ScopedTimerResolution1ms timer_guard;
    (void)timer_guard;
    EXPECT_FALSE(octulip::trace::pin_current_thread_to_ecore(0U));
    EXPECT_FALSE(octulip::trace::pin_current_thread_to_pcore(0U));
    EXPECT_FALSE(octulip::trace::boost_process_priority_high());
    octulip::trace::set_thread_name("coverage_gaps");
}

TEST(CoverageGapsTest, MemorySupervisorLeaseAndEpoch) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    uint8_t tiny_buf[8] = {};
    EXPECT_FALSE(sup->initialize_in_arena(nullptr, 64, 4));
    EXPECT_FALSE(sup->initialize_in_arena(tiny_buf, sizeof(tiny_buf), 4));

    ASSERT_TRUE(sup->initialize(4));

    // Out-of-bounds guards
    EXPECT_EQ(sup->get_feed_epoch(255), 0u);
    EXPECT_EQ(sup->bridge_harvest_acquire_locked(255, 0), nullptr);
    sup->bridge_harvest_release_locked(255, 0, 0);

    // Valid pool with empty petals
    EXPECT_EQ(sup->get_feed_epoch(0), 0u);
    EXPECT_EQ(sup->bridge_harvest_acquire_locked(0, 0), nullptr);

    // Advance petal 0: 0 -> 1 -> 2 (Ready)
    auto* feed_slot = sup->grant_feed_slot(0);
    ASSERT_NE(feed_slot, nullptr);
    sup->commit_feed(0, 16);
    EXPECT_GE(sup->get_feed_epoch(0), 1u);

    // Advance petal 0: 2 -> 3 -> 4 (Harvested)
    auto* grain_slot = sup->grant_grain_slot(0);
    ASSERT_NE(grain_slot, nullptr);
    sup->commit_grain(0);

    // Locked harvest acquire prevents raw release_harvest_slot
    auto* harvest_slot = sup->bridge_harvest_acquire_locked(0, 0);
    ASSERT_NE(harvest_slot, nullptr);
    EXPECT_FALSE(sup->release_harvest_slot(0));

    // Locked release decrements lease and releases the slot
    sup->bridge_harvest_release_locked(0, 0, 0);
    EXPECT_EQ(sup->get_feed_epoch(0), 0u);
}

TEST(CoverageGapsTest, WorkStealingIdlePoliciesAndSingleWorker) {
    using octulip::core::IdlePolicy;
    using octulip::core::OctulipTask;
    using octulip::core::WorkStealingRuntime;

    auto make_task = [](std::atomic<int>& counter) {
        OctulipTask task;
        task.fn = [](void* ctx, uint32_t) {
            static_cast<std::atomic<int>*>(ctx)->fetch_add(1, std::memory_order_relaxed);
        };
        task.arg = &counter;
        task.task_id = 1;
        return task;
    };

    {
        WorkStealingRuntime rt(2, false, 64, IdlePolicy::Hot, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }

    {
        WorkStealingRuntime rt(2, false, 64, IdlePolicy::Eco, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }

    {
        WorkStealingRuntime rt(1, false, 64, IdlePolicy::Adaptive, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }
}

TEST(CoverageGapsTest, ReorderBufferEdgeCases) {
    auto rb = std::make_unique<octulip::protocol::ReorderBuffer<16>>();

    octulip::security::SecureCacheCell pkt{};
    // Out-of-window (too old: 0 < expected_seq 1)
    pkt.header.sequence_id = 0;
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Empty commit_next returns nullopt
    EXPECT_FALSE(rb->commit_next().has_value());

    // Valid receive + duplicate receive rejected
    pkt.header.sequence_id = 1;
    EXPECT_TRUE(rb->receive_packet(pkt));
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Commit succeeds once, then nullopt
    EXPECT_TRUE(rb->commit_next().has_value());
    EXPECT_FALSE(rb->commit_next().has_value());
}

TEST(CoverageGapsTest, EpochGuardBackoffBranches) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    ASSERT_TRUE(sup->initialize(4));

    // Fill all 3 feed slots so acquire_feed_lossless exercises backoff.
    for (int i = 0; i < 3; ++i) {
        ASSERT_NE(sup->grant_feed_slot(0), nullptr);
    }

    std::thread releaser([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        sup->commit_feed(0, 8);
        auto* g = octulip::supervisor::EpochGuard::acquire_grain_lossless(*sup, 0);
        (void)g;
        sup->commit_grain(0);
        auto* h = octulip::supervisor::EpochGuard::acquire_harvest_lossless(*sup, 0);
        (void)h;
        octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 0);
    });

    auto* slot = octulip::supervisor::EpochGuard::acquire_feed_lossless(*sup, 0);
    ASSERT_NE(slot, nullptr);
    releaser.join();
}

TEST(CoverageGapsTest, RingAndDequeValidation) {
    using octulip::core::BoundedMpmcRing;
    using octulip::core::ChaseLevDeque;
    using octulip::core::OctulipTask;

    EXPECT_THROW((BoundedMpmcRing<int>(3)), std::invalid_argument);
    EXPECT_THROW(ChaseLevDeque(3), std::invalid_argument);

    ChaseLevDeque dq(4);
    OctulipTask task{};
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(dq.push(task));
    }
    EXPECT_FALSE(dq.push(task));
}

TEST(CoverageGapsTest, HybridEngineAnalyticalQueries) {
    octulip::storage::HybridDatabaseEngine db;
    EXPECT_TRUE(db.execute_query("SELECT a FROM t GROUP BY a").routed_to_duckdb);
    EXPECT_TRUE(db.execute_query("SELECT SUM(a) FROM t").routed_to_duckdb);
    EXPECT_FALSE(db.execute_query("INSERT INTO t VALUES (1)").routed_to_duckdb);
}

TEST(CoverageGapsTest, EpochGuardGrainHarvestBackoff) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    ASSERT_TRUE(sup->initialize(4));

    // No ready slot yet: acquire_grain_lossless must spin-backoff until producer commits.
    std::thread producer([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        ASSERT_NE(sup->grant_feed_slot(0), nullptr);
        sup->commit_feed(0, 8);
    });
    auto* grain = octulip::supervisor::EpochGuard::acquire_grain_lossless(*sup, 0);
    ASSERT_NE(grain, nullptr);
    producer.join();

    // No harvested slot yet: acquire_harvest_lossless must spin-backoff until grain commits.
    std::thread harvester([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        sup->commit_grain(0);
    });
    auto* harvest = octulip::supervisor::EpochGuard::acquire_harvest_lossless(*sup, 0);
    ASSERT_NE(harvest, nullptr);
    harvester.join();

    octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 0);
}
