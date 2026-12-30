#include <gtest/gtest.h>

#include "c_api/octulip_c_api.h"
#include "c_api/octulip_rt.h"
#include "core/cellular_allocator.hpp"
#include "core/profiler.hpp"
#include "core/topology.h"
#include "core/work_stealing_runtime.h"
#include "ecs/component_pool.hpp"
#include "ecs/registry.hpp"
#include "ecs/system_dispatcher.hpp"
#include "include/memory/tiered_memory.hpp"
#include "include/octulip.hpp"
#include "include/petal_slab_view.hpp"
#include "include/telemetry/seqlock.hpp"
#include "protocol/reorder_buffer.hpp"
#include "runtime/core_runtime_engine.hpp"
#include "supervisor/epoch_guard.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/topology_matrix.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

struct alignas(8) SplitLinePayload {
    uint64_t words[12]{}; // 96B > 56B -> exercises SplitLineStorage
};

struct NonMultiple8 {
    uint32_t a{0};
    uint32_t b{0};
    uint32_t c{0};
    uint32_t d{0};
    uint32_t e{0}; // 20B -> exercises non-8B-multiple padding branch
};

struct alignas(16) EcsPos {
    float x{0.0f}, y{0.0f}, z{0.0f}, w{0.0f};
};

struct alignas(16) EcsVel {
    float vx{0.0f}, vy{0.0f}, vz{0.0f}, vw{0.0f};
};

void drive_to_harvested(octulip::supervisor::OctahedralMemorySupervisor& sup, uint8_t pool) {
    auto* f{sup.grant_feed_slot(pool)};
    ASSERT_NE(f, nullptr);
    ASSERT_TRUE(sup.commit_feed(pool, f, 64));
    auto* g{sup.grant_grain_slot(pool)};
    ASSERT_NE(g, nullptr);
    ASSERT_TRUE(sup.commit_grain(pool, g));
}

} // namespace

TEST(CoreSupervisorHardening, SupervisorOwnershipSwapExhaustionAndSlabs) {
    using octulip::supervisor::OctahedralMemorySupervisor;
    auto sup{std::make_unique<OctahedralMemorySupervisor>()};
    ASSERT_TRUE(sup->initialize(2));

    // Invalid pool / null bank paths
    EXPECT_EQ(sup->grant_feed_slot(255), nullptr);
    EXPECT_EQ(sup->grant_grain_slot(255), nullptr);
    EXPECT_EQ(sup->grant_harvest_slot(255), nullptr);
    EXPECT_EQ(sup->grant_slab_slot(255), nullptr);
    sup->commit_feed(255, 8);
    sup->commit_grain(255);
    EXPECT_FALSE(sup->commit_feed(255, nullptr, 8));
    EXPECT_FALSE(sup->commit_grain(255, nullptr));
    EXPECT_FALSE(sup->release_harvest_slot(255));
    EXPECT_FALSE(sup->release_harvest_slot(255, nullptr));
    EXPECT_EQ(sup->slab_active_count(255), 0u);
    EXPECT_EQ(sup->slab_capacity(255), 0u);
    EXPECT_EQ(sup->get_capacity(255), 0u);
    EXPECT_EQ(sup->get_harvest_epoch(0), 1u);
    EXPECT_EQ(sup->get_active_count(0), 3u);
    sup->return_slab_slot(255, nullptr);

    // Ownership-safe wrong-bank & wrong-state commits
    auto* f0{sup->grant_feed_slot(0)};
    auto* f1{sup->grant_feed_slot(1)};
    ASSERT_NE(f0, nullptr);
    ASSERT_NE(f1, nullptr);
    EXPECT_FALSE(sup->commit_feed(0, f1, 32)); // wrong bank pointer
    EXPECT_FALSE(sup->commit_grain(0, f0));    // still Writing (state 1)
    EXPECT_FALSE(sup->release_harvest_slot(0, f0));
    ASSERT_TRUE(sup->commit_feed(0, f0, 32));
    EXPECT_FALSE(sup->commit_feed(0, f0, 32)); // already Ready (state 2)
    ASSERT_TRUE(sup->commit_feed(1, f1, 32));

    auto* g0{sup->grant_grain_slot(0)};
    ASSERT_NE(g0, nullptr);
    EXPECT_FALSE(sup->commit_grain(0, f1));
    ASSERT_TRUE(sup->commit_grain(0, g0));
    EXPECT_FALSE(sup->commit_grain(0, g0)); // already Harvested (state 4)

    // Lease-guarded release blocks pointer-owned release too
    auto* leased{sup->bridge_harvest_acquire_locked(0, 0)};
    ASSERT_NE(leased, nullptr);
    EXPECT_FALSE(sup->release_harvest_slot(0, leased));
    sup->bridge_harvest_release_locked(0, 0, 0);

    // Unlocked bridge acquire/release
    drive_to_harvested(*sup, 0);
    auto* ul{sup->bridge_harvest_acquire(0, 0)};
    ASSERT_NE(ul, nullptr);
    sup->bridge_harvest_release(0, 0, 0);

    // Occupy all 3 petals of all 3 neighbors of pool 0 ({1, 2, 4}) to hit swap exhaustion
    // First drain pool 1's ready slot so we can occupy cleanly
    (void)sup->grant_grain_slot(1);
    while (sup->grant_feed_slot(1) != nullptr) {}
    while (sup->grant_feed_slot(2) != nullptr) {}
    while (sup->grant_feed_slot(4) != nullptr) {}

    drive_to_harvested(*sup, 0);
    auto* h0{sup->grant_harvest_slot(0)};
    ASSERT_NE(h0, nullptr);
    // release_harvest_slot still succeeds cleanly even when try_swap_with_neighbor finds no free neighbor
    EXPECT_TRUE(sup->release_harvest_slot(0, h0));

    // Slab expansion beyond initial capacity (2) + return
    auto* s0{sup->grant_slab_slot(3)};
    auto* s1{sup->grant_slab_slot(3)};
    auto* s2{sup->grant_slab_slot(3)}; // triggers expand_pool_locked
    ASSERT_NE(s0, nullptr);
    ASSERT_NE(s1, nullptr);
    ASSERT_NE(s2, nullptr);
    EXPECT_GE(sup->slab_capacity(3), 4u);
    EXPECT_EQ(sup->slab_active_count(3), 3u);
    sup->return_slab_slot(3, s2);
    sup->return_slab_slot(3, s1);
    sup->return_slab_slot(3, s0);
    EXPECT_EQ(sup->slab_active_count(3), 0u);

    // Topology matrix runtime edge checks
    EXPECT_FALSE(octulip::supervisor::pool_has_edge(255, 0));
    EXPECT_FALSE(octulip::supervisor::pool_has_edge(0, 255));
    EXPECT_TRUE(octulip::supervisor::verify_octahedral_symmetry());
    for (uint8_t p{0}; p < octulip::core::POOL_COUNT; ++p) {
        for (uint8_t e{0}; e < 3; ++e) {
            const uint8_t nb{octulip::supervisor::get_neighbor_pool(p, e)};
            EXPECT_TRUE(octulip::supervisor::pool_has_edge(p, nb));
        }
    }

    // EpochGuard invalid pool guards
    EXPECT_EQ(octulip::supervisor::EpochGuard::acquire_feed_lossless(*sup, 255), nullptr);
    EXPECT_EQ(octulip::supervisor::EpochGuard::acquire_grain_lossless(*sup, 255), nullptr);
    EXPECT_EQ(octulip::supervisor::EpochGuard::acquire_harvest_lossless(*sup, 255), nullptr);
    octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 255);
    octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 255, nullptr);

    sup->reset();
}

TEST(CoreSupervisorHardening, ReorderBufferOutOfOrderDuplicatesAndWrap) {
    octulip::protocol::ReorderBuffer<16> rb;
    auto make_pkt = [](uint32_t seq) {
        octulip::security::SecureCacheCell c{};
        c.header.sequence_id = seq;
        return c;
    };

    EXPECT_EQ(rb.get_expected_seq(), 1u);
    EXPECT_FALSE(rb.commit_next().has_value());
    EXPECT_FALSE(rb.receive_packet(make_pkt(0)));   // stale
    EXPECT_FALSE(rb.receive_packet(make_pkt(17)));  // above window

    // Reverse arrival 16..1
    for (uint32_t s{16}; s >= 1; --s) {
        EXPECT_TRUE(rb.receive_packet(make_pkt(s)));
    }
    // Duplicate on Ready slot rejected
    EXPECT_FALSE(rb.receive_packet(make_pkt(5)));
    for (uint32_t s{1}; s <= 16; ++s) {
        const auto got{rb.commit_next()};
        ASSERT_TRUE(got.has_value());
        EXPECT_EQ(got->header.sequence_id, s);
    }
    EXPECT_EQ(rb.get_expected_seq(), 17u);

    // Multi-window concurrent wrap stress
    std::atomic<uint32_t> produced{0};
    std::atomic<bool> done{false};
    std::thread prod([&]() {
        for (uint32_t s{17}; s <= 80; ++s) {
            while (!rb.receive_packet(make_pkt(s))) {
                std::this_thread::yield();
            }
            produced.fetch_add(1, std::memory_order_relaxed);
        }
        done.store(true, std::memory_order_release);
    });
    uint32_t next{17};
    while (next <= 80) {
        if (auto c = rb.commit_next()) {
            EXPECT_EQ(c->header.sequence_id, next);
            ++next;
        } else {
            std::this_thread::yield();
        }
    }
    prod.join();
    EXPECT_EQ(produced.load(), 64u);
}

TEST(CoreSupervisorHardening, TopologyHelpersWindowsAndLinux) {
    const auto topo{octulip::core::detect_cpu_topology()};
    EXPECT_GE(topo.num_logical, 1u);
    EXPECT_GE(topo.num_physical, 1u);
    EXPECT_FALSE(topo.worker_order.empty());

#if defined(__linux__)
    uint32_t rep{0};
    bool smt{false};
    EXPECT_TRUE(octulip::core::detail::parse_sibling_list("0,4", 0, rep, smt));
    EXPECT_EQ(rep, 0u);
    EXPECT_TRUE(smt);
    EXPECT_TRUE(octulip::core::detail::parse_sibling_list("2-5", 2, rep, smt));
    EXPECT_EQ(rep, 2u);
    EXPECT_TRUE(smt);
    EXPECT_TRUE(octulip::core::detail::parse_sibling_list("3", 3, rep, smt));
    EXPECT_EQ(rep, 3u);
    EXPECT_FALSE(smt);
    EXPECT_TRUE(octulip::core::detail::parse_sibling_list("7-5", 7, rep, smt));
    EXPECT_FALSE(octulip::core::detail::parse_sibling_list("", 0, rep, smt));
    EXPECT_FALSE(octulip::core::detail::parse_sibling_list("abc", 0, rep, smt));

    // read_uint_file missing & valid temp file
    uint64_t val{0};
    EXPECT_FALSE(octulip::core::detail::read_uint_file("/tmp/__oct_no_such_uint__", val));
    const std::string tmp{"/tmp/oct_cov_uint.txt"};
    {
        std::ofstream ofs(tmp);
        ofs << "2400000\n";
    }
    EXPECT_TRUE(octulip::core::detail::read_uint_file(tmp, val));
    EXPECT_EQ(val, 2400000u);
    std::filesystem::remove(tmp);

    // Hybrid classification & finalization
    octulip::core::CpuTopology t_hyb{};
    std::map<uint32_t, octulip::core::detail::LinuxCoreRep> phys{
        {0, {0, 1024}}, {1, {1, 512}}, {2, {2, 0}}};
    octulip::core::detail::finalize_linux_cores(t_hyb, phys);
    EXPECT_TRUE(t_hyb.hybrid);
    EXPECT_EQ(t_hyb.e_core_count, 2u);
    EXPECT_EQ(t_hyb.num_physical, 3u);

    octulip::core::CpuTopology t_uni{};
    std::map<uint32_t, octulip::core::detail::LinuxCoreRep> uni{{0, {0, 1000}}, {1, {1, 1000}}};
    octulip::core::detail::finalize_linux_cores(t_uni, uni);
    EXPECT_FALSE(t_uni.hybrid);
#elif defined(_WIN32)
    octulip::core::CpuTopology t_hyb{};
    std::vector<octulip::core::detail::WindowsCoreRep> cores{{0, 0}, {1, 1}, {2, 0}};
    octulip::core::detail::finalize_windows_cores(t_hyb, cores, 4);
    EXPECT_TRUE(t_hyb.hybrid);
    EXPECT_EQ(t_hyb.e_core_count, 2u);
    EXPECT_EQ(t_hyb.num_physical, 3u);
    EXPECT_EQ(t_hyb.num_logical, 4u);
#endif
}

TEST(CoreSupervisorHardening, WorkStealingPoliciesNonPow2AndBackpressure) {
    using octulip::core::IdlePolicy;
    using octulip::core::OctulipTask;
    using octulip::core::WorkStealingRuntime;

    std::atomic<int> done{0};
    auto inc_fn = [](void* arg, uint32_t) {
        static_cast<std::atomic<int>*>(arg)->fetch_add(1, std::memory_order_relaxed);
    };

    // Non-power-of-2 workers (3) with Eco idle policy + explicit & RR submit
    WorkStealingRuntime rt3(3, false, 16, IdlePolicy::Eco, false);
    OctulipTask task{inc_fn, &done, 1};
    EXPECT_FALSE(rt3.submit(task)); // stopped runtime rejects
    rt3.start();
    rt3.start(); // idempotent
    for (uint32_t i{0}; i < 120; ++i) {
        task.task_id = i + 1;
        EXPECT_TRUE(rt3.submit(task, (i % 4 == 0) ? (i % 3) : WorkStealingRuntime::kRoundRobin));
    }
    EXPECT_TRUE(rt3.wait_idle(UINT64_MAX));
    EXPECT_EQ(done.load(), 120);
    const auto st{rt3.get_stats()};
    EXPECT_EQ(st.active_workers, 3u);
    EXPECT_GE(st.total_tasks_executed, 120u);
    rt3.stop();
    rt3.stop(); // idempotent

    // Tiny inbox (4) + blocking task triggers wait_idle timeout & submit spin/stop
    std::atomic<bool> gate{true};
    auto block_fn = [](void* arg, uint32_t) {
        auto* g{static_cast<std::atomic<bool>*>(arg)};
        while (g->load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(1ms);
        }
    };
    WorkStealingRuntime rt_tiny(1, false, 4, IdlePolicy::Adaptive, false);
    rt_tiny.start();
    ASSERT_TRUE(rt_tiny.submit({block_fn, &gate, 1}, 0));
    EXPECT_FALSE(rt_tiny.wait_idle(10'000'000ULL));
    gate.store(false, std::memory_order_release);
    EXPECT_TRUE(rt_tiny.wait_idle(2'000'000'000ULL));
    rt_tiny.stop();
}

TEST(CoreSupervisorHardening, SeqlockEngineSlabAndTieredMemory) {
    // Seqlock<T> blocking read(), non-8B-multiple, split-line
    octulip::telemetry::Seqlock<NonMultiple8> sql_nm(NonMultiple8{1, 2, 3, 4, 5});
    EXPECT_EQ(sql_nm.sequence(), 0u);
    const auto nm{sql_nm.read()};
    EXPECT_EQ(nm.e, 5u);
    sql_nm.publish(NonMultiple8{10, 20, 30, 40, 50});
    EXPECT_EQ(sql_nm.read().e, 50u);
    EXPECT_EQ(sql_nm.sequence(), 2u);

    octulip::telemetry::Seqlock<SplitLinePayload> sql_sp;
    std::atomic<bool> stop{false};
    std::thread rd([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            const auto snap{sql_sp.read()};
            for (int i{1}; i < 12; ++i) {
                EXPECT_EQ(snap.words[i], snap.words[0]);
            }
        }
    });
    for (uint64_t k{1}; k <= 1000; ++k) {
        SplitLinePayload p{};
        for (auto& w : p.words) w = k;
        sql_sp.publish(p);
    }
    stop.store(true, std::memory_order_release);
    rd.join();

    // octulip::Engine error guards & slab batch round-trip
    octulip::Engine eng;
    EXPECT_FALSE(eng.is_initialized());
    EXPECT_TRUE(eng.acquire_neighbor_view(0, 0).empty());
    eng.release_neighbor_view(0, 0, 0);
    eng.commit_feed_buffer(0, 8);
    ASSERT_TRUE(eng.init({.enable_crash_protection = false}));
    EXPECT_TRUE(eng.is_initialized());
    eng.push_packet<uint64_t>(0, nullptr, 1, 7); // null with count!=0 ignored
    eng.push_packet<uint64_t>(0, nullptr, octulip::core::BankPayload::USABLE_DATA_SIZE, 7); // overflow ignored
    eng.push_packet<uint64_t>(255, nullptr, 0, 7); // invalid pool ignored
    EXPECT_EQ(eng.push_slab_batch<uint64_t>(255, std::span<const uint64_t>{}, 0), 0u);
    eng.process_in_place(255, [](octulip::core::BankPayload&) {});
    eng.harvest_slab_batch<uint64_t>(255, [](std::span<const uint64_t>) {});
    eng.harvest_packet(255, [](const octulip::core::BankPayload&) {});
    const uint64_t pkts[2]{123ULL, 456ULL};
    eng.push_packet<uint64_t>(1, pkts, 2, 77);
    eng.push_packet<uint64_t>(2, nullptr, 0, 88);
    eng.process_in_place(1, [](octulip::core::BankPayload&) {});
    eng.harvest_packet(1, [](const octulip::core::BankPayload& b) {
        EXPECT_EQ(b.header.tag, 77u);
    });
    uint64_t items[4]{11, 22, 33, 44};
    EXPECT_EQ(eng.push_slab_batch<uint64_t>(0, items, 99), 4u);
    eng.process_in_place(0, [](octulip::core::BankPayload& b) {
        EXPECT_EQ(b.header.tag, 99u);
    });
    std::size_t got_cnt{0};
    eng.harvest_slab_batch<uint64_t>(0, [&](std::span<const uint64_t> sp) {
        got_cnt = sp.size();
    });
    EXPECT_EQ(got_cnt, 4u);
    eng.commit_feed_buffer(0, octulip::core::BankPayload::USABLE_DATA_SIZE + 1); // over-size ignored
    (void)eng.raw_supervisor();

    // Tiered memory: PinnedMemoryArena invalid sizes
    octulip::backend::PinnedMemoryArena arena;
    EXPECT_FALSE(arena.allocate(0));
    EXPECT_FALSE(arena.allocate(std::numeric_limits<std::size_t>::max()));
    arena.emergency_release();

    // ECS OctahedralRegistry
    octulip::supervisor::OctahedralMemorySupervisor ecs_sup;
    ASSERT_TRUE(ecs_sup.initialize(2));
    octulip::ecs::OctahedralRegistry reg(ecs_sup);
    const auto e1{reg.create_entity(0)};
    const auto e2{reg.create_entity(0)};
    EXPECT_TRUE(reg.is_valid(e1));
    EXPECT_TRUE(reg.is_valid(e2));
    EXPECT_TRUE(reg.create_entity(255).is_null());
    EXPECT_FALSE(reg.is_valid(octulip::ecs::Entity{}));
}

TEST(CoreSupervisorHardening, RuntimeEngineEcsAndCapiEdgeCases) {
    // CoreRuntimeEngine failed init (over max banks) + quarantine reroute + NaN telemetry
    {
        octulip::runtime::CoreEngineConfig bad{};
        bad.initial_slab_banks_per_pool = octulip::core::MAX_BANK_COUNT + 1;
        bad.enable_rt_guard = false;
        octulip::runtime::CoreRuntimeEngine eng(bad);
        EXPECT_FALSE(eng.initialize());
        EXPECT_EQ(eng.acquire_slab(0), nullptr);
        eng.release_slab(0, nullptr);
        eng.record_epoch_telemetry(1.0f);
    }
    {
        octulip::runtime::CoreEngineConfig cfg{};
        cfg.initial_slab_banks_per_pool = 1;
        cfg.requested_workers = 2;
        cfg.enable_rt_guard = false;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.cold_core_id = 0;
        octulip::runtime::CoreRuntimeEngine eng(cfg);
        ASSERT_TRUE(eng.initialize());
        EXPECT_TRUE(eng.initialize()); // idempotent
        EXPECT_TRUE(eng.is_arena_backed());
        uint8_t routed{255};
        auto* bank{eng.acquire_slab(0, &routed)};
        ASSERT_NE(bank, nullptr);
        eng.release_slab(routed, bank);
        eng.record_epoch_telemetry(std::numeric_limits<float>::quiet_NaN(), 0);
        eng.record_epoch_telemetry(-5.0f, 1);
        eng.record_epoch_telemetry(2.5f, 0);
        EXPECT_GE(eng.active_bandit_arm(), 0);
        EXPECT_GT(eng.active_tuning_profile().ecs_chunk_size, 0u);
        eng.shutdown();
    }

    // C-API null / invalid guards
    EXPECT_FALSE(octulip_push_packet(nullptr, nullptr));
    EXPECT_FALSE(octulip_pop_packet(nullptr, nullptr));
    EXPECT_EQ(octulip_execute_sql(nullptr, nullptr, nullptr), -1);
    EXPECT_EQ(octulip_get_processed_count(nullptr), 0u);
    octulip_destroy(nullptr);
    OctulipMat4 mat{};
    octulip_math_batch_transform_aos(mat, nullptr, 0);
    octulip_math_batch_transform_aos(mat, nullptr, (1u << 25));
    octulip_rt_process_exit();

    // CellularAllocator inflate/deflate/swap edges
    octulip::core::CellularAllocator<256> alloc;
    EXPECT_TRUE(alloc.inflate(128));  // <= current is no-op
    EXPECT_TRUE(alloc.inflate(512));
    EXPECT_TRUE(alloc.deflate(0));    // 0 is no-op
    EXPECT_TRUE(alloc.deflate(128));
    alloc.swap_banks(true);

    // Profiler end-to-end (active, duplicate begin, nullptr names, bad path, valid JSON)
    auto& prof{octulip::core::Profiler::get()};
    prof.end_profile("/tmp/__oct_inactive.json"); // inactive no-op
    prof.begin_profile("/tmp/oct_cov_prof.json");
    prof.begin_profile("/tmp/oct_cov_prof.json"); // already active no-op
    {
        octulip::core::ScopeTimer t1("cov_scope", "test");
        octulip::core::ScopeTimer t2(nullptr, nullptr);
    }
    prof.end_profile("/no_such_dir_oct/bad.json");
    prof.begin_profile("/tmp/oct_cov_prof.json");
    {
        octulip::core::ScopeTimer t3("cov_scope2", "cat");
    }
    const std::string prof_path{"__oct_cov_prof__.json"};
    prof.end_profile(prof_path.c_str());
    EXPECT_TRUE(std::filesystem::exists(prof_path));
    std::filesystem::remove(prof_path);

    // C-API full lifecycle (create -> push -> pop -> sql -> count -> math -> destroy)
#if __has_include("security/license_manager.hpp")
    EXPECT_EQ(octulip_create(), nullptr);
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
#endif
    auto* handle{octulip_create()};
    ASSERT_NE(handle, nullptr);
    OctulipPacket pkt{};
    pkt.id = 2; // out-of-order first: pop should return false until seq 1 arrives
    pkt.x = 2.0f;
    EXPECT_TRUE(octulip_push_packet(handle, &pkt));
    OctulipPacket out_pkt{};
    EXPECT_FALSE(octulip_pop_packet(handle, &out_pkt));
    pkt.id = 1;
    pkt.x = 1.0f;
    EXPECT_TRUE(octulip_push_packet(handle, &pkt));
    EXPECT_TRUE(octulip_pop_packet(handle, &out_pkt));
    EXPECT_EQ(out_pkt.id, 1u);
    EXPECT_TRUE(octulip_pop_packet(handle, &out_pkt));
    EXPECT_EQ(out_pkt.id, 2u);
    int32_t routed{0};
    EXPECT_GE(octulip_execute_sql(handle, "SELECT COUNT(*) FROM t", &routed), 0);
    EXPECT_GE(octulip_get_processed_count(handle), 1u);
    float aos[4]{1.0f, 2.0f, 3.0f, 1.0f};
    octulip_math_batch_transform_aos(mat, aos, 1);
    octulip_destroy(handle);
}

TEST(CoreSupervisorHardening, Round3EdgeCoverageAndContention) {
    // 1. Supervisor edge paths (invalid args, epochs, capacities, arena errors)
    {
        octulip::supervisor::OctahedralMemorySupervisor sup;
        EXPECT_FALSE(sup.initialize(octulip::core::MAX_BANK_COUNT + 1));
        EXPECT_FALSE(sup.initialize_in_arena(nullptr, 0, 1));
        std::array<uint8_t, 16> tiny{};
        EXPECT_FALSE(sup.initialize_in_arena(tiny.data(), tiny.size(), 1));
        EXPECT_FALSE(sup.initialize_in_arena(tiny.data(), tiny.size(), octulip::core::MAX_BANK_COUNT + 1));
        EXPECT_EQ(sup.get_feed_epoch(octulip::core::POOL_COUNT), 0u);
        EXPECT_EQ(sup.get_capacity(octulip::core::POOL_COUNT), 0u);
        sup.bridge_harvest_release_locked(octulip::core::POOL_COUNT, 0, 0);

        ASSERT_TRUE(sup.initialize(2));
        EXPECT_EQ(sup.get_feed_epoch(0), 0u);
        EXPECT_EQ(sup.get_capacity(0), 2u);
        drive_to_harvested(sup, 0);
        EXPECT_GE(sup.get_feed_epoch(0), 1u);
        auto* h{sup.grant_harvest_slot(0)};
        ASSERT_NE(h, nullptr);
        sup.bridge_harvest_release_locked(0, 0, 1);
        sup.reset();
    }

    // 2. PagedBumpArena shield mission tracking overflow (> kMaxShieldMissions)
    {
        octulip::memory::PagedBumpArena<4096, 16, 55, 64> arena;
        // Fill normal chunks past 85% HWM (14 * 4096 / 65536 = 87.5%)
        for (uint32_t m{1}; m <= 14; ++m) {
            const octulip::memory::TierBlockMeta meta{
                .tag = octulip::memory::TierTag::StaticAsset,
                .mission_id = m,
                .estimated_work_ns = 0
            };
            EXPECT_TRUE(arena.allocate(meta, 4096, 64).accepted());
        }
        EXPECT_TRUE(arena.shield_active());
        // Now push > 256 distinct missions into shield to hit shield_overflow_untracked_
        for (uint32_t m{100}; m <= 370; ++m) {
            const octulip::memory::TierBlockMeta meta{
                .tag = octulip::memory::TierTag::StaticAsset,
                .mission_id = m,
                .estimated_work_ns = 0
            };
            EXPECT_TRUE(arena.allocate(meta, 64, 64).accepted());
            // Re-record same mission_id (early-return branch)
            EXPECT_TRUE(arena.allocate(meta, 64, 64).accepted());
        }
        for (uint32_t m{100}; m <= 370; ++m) {
            arena.reclaim_mission(m);
        }
        for (uint32_t m{1}; m <= 14; ++m) {
            arena.reclaim_mission(m);
        }
        arena.reset_all();
    }

    // 3. Seqlock<T> concurrent write-during-read contention (try_read fail + spin read)
    {
        octulip::telemetry::Seqlock<SplitLinePayload> lock;
        std::atomic<bool> stop{false};
        std::thread writer([&]() {
            uint64_t seq{1};
            while (!stop.load(std::memory_order_relaxed)) {
                SplitLinePayload p{};
                for (auto& w : p.words) w = seq;
                lock.publish(p);
                ++seq;
            }
        });
        uint64_t retries{0};
        for (int i{0}; i < 4000; ++i) {
            SplitLinePayload out{};
            if (!lock.try_read(out)) {
                ++retries;
            } else {
                const uint64_t ref{out.words[0]};
                for (const uint64_t w : out.words) {
                    EXPECT_EQ(w, ref);
                }
            }
            const auto snap{lock.read()};
            EXPECT_EQ(snap.words[0], snap.words[11]);
        }
        stop.store(true, std::memory_order_release);
        writer.join();
        (void)retries;
    }

    // 4. BoundedMpmcRing non-pow2 exception + WorkStealingRuntime stopped submit
    EXPECT_THROW((octulip::core::BoundedMpmcRing<uint64_t>(3)), std::invalid_argument);
    {
        octulip::core::WorkStealingRuntime rt(1, false, 4, octulip::core::IdlePolicy::Hot, false);
        octulip::core::OctulipTask t{};
        t.fn = [](void*, uint32_t) {};
        EXPECT_FALSE(rt.submit(t));
        rt.start();
        std::atomic<int> count{0};
        t.arg = &count;
        t.fn = [](void* arg, uint32_t) {
            static_cast<std::atomic<int>*>(arg)->fetch_add(1, std::memory_order_relaxed);
        };
        for (int i{0}; i < 32; ++i) {
            EXPECT_TRUE(rt.submit(t));
        }
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        EXPECT_EQ(count.load(), 32);
        rt.stop();
    }

    // 5. octulip_rt_clock_end with saturated start_ovh (ramp-boosted or frequency-capped)
    {
        uint64_t end_ovh{0};
        OctulipRtDiagnosis diag{};
        EXPECT_EQ(octulip_rt_clock_end(std::numeric_limits<uint64_t>::max(), &end_ovh, &diag), 0);
        EXPECT_TRUE(diag.ramp_detected == 1 || diag.cap_detected == 1);
    }

    // 6. C-API null, invalid, uninitialized, and CoreEngine config edges
#if __has_include("security/license_manager.hpp")
    ASSERT_TRUE(octulip_verify_license("OCTU-LIP-TEST-0001-0002-0003-0004"));
#endif
    {
        OctulipRuntimeConfig bad_rt{};
        bad_rt.num_workers = 1;
        bad_rt.inbox_capacity = 3; // non-power-of-two
        EXPECT_EQ(octulip_runtime_create_ex(&bad_rt), nullptr);
        EXPECT_EQ(octulip_runtime_get_core_map(nullptr, nullptr, 0), 0u);
        octulip_runtime_destroy(nullptr);
        octulip_runtime_start(nullptr);
        octulip_runtime_stop(nullptr);
        octulip_runtime_get_stats(nullptr, nullptr);
        EXPECT_FALSE(octulip_encrypt_packet(nullptr, 1, 2));
        EXPECT_FALSE(octulip_decrypt_packet(nullptr, 1, 2));

        auto* eng{octulip_engine_create()};
        ASSERT_NE(eng, nullptr);
        EXPECT_EQ(octulip_engine_acquire_feed(nullptr, 0), nullptr);
        EXPECT_EQ(octulip_engine_acquire_feed(eng, octulip::core::POOL_COUNT), nullptr);
        EXPECT_EQ(octulip_engine_acquire_feed(eng, 0), nullptr); // not initialized
        octulip_engine_commit_feed(nullptr, 0, 0);
        octulip_engine_commit_feed(eng, octulip::core::POOL_COUNT, 0);
        octulip_engine_commit_feed(eng, 0, octulip::core::BankPayload::USABLE_DATA_SIZE + 1);
        octulip_engine_commit_feed(eng, 0, 16); // not initialized
        EXPECT_EQ(octulip_ecs_create_registry(nullptr), nullptr);
        EXPECT_EQ(octulip_ecs_create_registry(eng), nullptr); // not initialized
        octulip_engine_destroy(eng);

        OctulipCoreEngineConfig ce_hot{};
        ce_hot.requested_workers = 1;
        ce_hot.initial_slab_banks_per_pool = 1;
        ce_hot.idle_policy = 0; // Hot
        ce_hot.duckdb_path = ":memory:";
        ce_hot.duckdb_threads = 1;
        auto* h_hot{octulip_core_engine_create(&ce_hot)};
        ASSERT_NE(h_hot, nullptr);
        octulip_core_engine_destroy(h_hot);

        OctulipCoreEngineConfig ce_eco{};
        ce_eco.requested_workers = 1;
        ce_eco.initial_slab_banks_per_pool = 1;
        ce_eco.idle_policy = 2; // Eco
        auto* h_eco{octulip_core_engine_create(&ce_eco)};
        ASSERT_NE(h_eco, nullptr);
        octulip_core_engine_destroy(h_eco);

        OctulipCoreEngineConfig ce_bad{};
        ce_bad.requested_workers = 1;
        ce_bad.initial_slab_banks_per_pool = octulip::core::MAX_BANK_COUNT + 1;
        EXPECT_EQ(octulip_core_engine_create(&ce_bad), nullptr);
        octulip_core_engine_destroy(nullptr);
    }

    // 7. CoreRuntimeEngine rt_diagnosis() accessor & enable_rt_guard path
    {
        octulip::runtime::CoreEngineConfig cfg{};
        cfg.initial_slab_banks_per_pool = 1;
        cfg.requested_workers = 1;
        cfg.enable_rt_guard = true;
        cfg.duckdb.db_path = ":memory:";
        octulip::runtime::CoreRuntimeEngine eng(cfg);
        if (eng.initialize()) {
            const auto& d{eng.rt_diagnosis()};
            EXPECT_GE(d.verdict[0], '\0');
            eng.shutdown();
        }
    }

    // 8. EpochGuard concurrent backoff (acquire_harvest_lossless + release_harvest_lossless)
    {
        octulip::supervisor::OctahedralMemorySupervisor sup;
        ASSERT_TRUE(sup.initialize(2));
        octulip::core::BankPayload* delayed_h{nullptr};
        std::thread producer([&]() {
            std::this_thread::sleep_for(2ms);
            drive_to_harvested(sup, 0);
        });
        delayed_h = octulip::supervisor::EpochGuard::acquire_harvest_lossless(sup, 0);
        producer.join();
        ASSERT_NE(delayed_h, nullptr);
        octulip::supervisor::EpochGuard::release_harvest_lossless(sup, 0, delayed_h);

        // release_harvest_lossless backoff when slot is not yet in harvested state
        drive_to_harvested(sup, 1);
        std::atomic<octulip::core::BankPayload*> granted{nullptr};
        std::thread waiter([&]() {
            std::this_thread::sleep_for(2ms);
            granted.store(sup.grant_harvest_slot(1), std::memory_order_release);
        });
        octulip::supervisor::EpochGuard::release_harvest_lossless(sup, 1);
        waiter.join();
        ASSERT_NE(granted.load(std::memory_order_acquire), nullptr);
    }

    // 9. BankComponentStorage unbound push() and registry mismatch guards
    {
        octulip::ecs::BankComponentStorage<EcsPos> pool;
        pool.bind_bank(nullptr);
        EXPECT_EQ(pool.push(EcsPos{}), std::numeric_limits<uint32_t>::max());
        EXPECT_TRUE(pool.can_allocate(1));
    }
}

TEST(CoreSupervisorHardening, MultiPetalBridgeLeaseVsReleaseStress) {
    using octulip::core::BankPayload;
    using octulip::core::BankState;
    using octulip::supervisor::OctahedralMemorySupervisor;

    // 1. Deterministic multi-petal bridge-lease isolation:
    //    - Acquire two bridge leases on two harvested petals of pool 0.
    //    - Release one bridge lease while the second remains active:
    //      the first petal must recycle back to state 0 (grant_feed_slot succeeds)
    //      while raw release_harvest_slot remains blocked until the second lease ends.
    {
        OctahedralMemorySupervisor sup;
        ASSERT_TRUE(sup.initialize(2));
        for (int k{0}; k < 3; ++k) {
            auto* f{sup.grant_feed_slot(0)};
            ASSERT_NE(f, nullptr);
            f->data[0] = static_cast<uint8_t>(0xA1 + k);
            ASSERT_TRUE(sup.commit_feed(0, f, 64));
            auto* g{sup.grant_grain_slot(0)};
            ASSERT_NE(g, nullptr);
            ASSERT_TRUE(sup.commit_grain(0, g));
        }

        auto* b1{sup.bridge_harvest_acquire_locked(0, 0)};
        auto* b2{sup.bridge_harvest_acquire_locked(0, 1)};
        ASSERT_NE(b1, nullptr);
        ASSERT_NE(b2, nullptr);
        EXPECT_NE(b1, b2);
        EXPECT_EQ(b1->header.status, BankState::Harvested);
        EXPECT_EQ(b2->header.status, BankState::Harvested);

        auto* h3{sup.grant_harvest_slot(0)};
        ASSERT_NE(h3, nullptr);
        EXPECT_NE(h3, b1);
        EXPECT_NE(h3, b2);

        // Both raw overloads must refuse while any bridge lease is held.
        EXPECT_FALSE(sup.release_harvest_slot(0));
        EXPECT_FALSE(sup.release_harvest_slot(0, h3));

        // Release one bridge lease while b2 is still active.
        sup.bridge_harvest_release_locked(0, 0, 0);
        // Second bridge lease is still active -> raw release still blocked.
        EXPECT_FALSE(sup.release_harvest_slot(0));
        EXPECT_FALSE(sup.release_harvest_slot(0, h3));
        EXPECT_EQ(b2->header.status, BankState::Harvested);
        // One petal was freed despite the second active bridge lease.
        auto* recycled{sup.grant_feed_slot(0)};
        ASSERT_NE(recycled, nullptr);
        ASSERT_TRUE(sup.commit_feed(0, recycled, 32));

        // Release second bridge lease -> raw release on h3 now succeeds.
        sup.bridge_harvest_release_locked(0, 1, 0);
        EXPECT_TRUE(sup.release_harvest_slot(0, h3));
        sup.reset();
    }

    // 2. Concurrent multi-petal stress: bridge_harvest_acquire_locked / release_locked
    //    vs grant_harvest_slot / release_harvest_slot and producer/consumer pipeline.
    {
        OctahedralMemorySupervisor sup;
        ASSERT_TRUE(sup.initialize(4));

        std::atomic<bool> stop{false};
        std::atomic<uint64_t> bridge_ops{0};
        std::atomic<uint64_t> raw_releases{0};
        std::atomic<uint64_t> produced{0};

        std::thread pipeline([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                if (auto* f = sup.grant_feed_slot(0)) {
                    f->data[0] = 0x5Au;
                    f->header.tag = 0x5A5A5A5AULL;
                    if (sup.commit_feed(0, f, 64)) {
                        produced.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (auto* g = sup.grant_grain_slot(0)) {
                    (void)sup.commit_grain(0, g);
                }
            }
        });

        std::array<std::thread, 2> bridges;
        for (size_t b_idx{0}; b_idx < bridges.size(); ++b_idx) {
            bridges[b_idx] = std::thread([&, b_idx]() {
                for (int iter{0}; iter < 600; ++iter) {
                    if (auto* bank = sup.bridge_harvest_acquire_locked(
                            0, static_cast<uint8_t>(b_idx))) {
                        EXPECT_EQ(bank->header.status, BankState::Harvested);
                        EXPECT_EQ(bank->data[0], 0x5Au);
                        EXPECT_EQ(bank->header.tag, 0x5A5A5A5AULL);
                        EXPECT_FALSE(sup.release_harvest_slot(0));
                        EXPECT_FALSE(sup.release_harvest_slot(0, bank));
                        bridge_ops.fetch_add(1, std::memory_order_relaxed);
                        sup.bridge_harvest_release_locked(
                            0, static_cast<uint8_t>(b_idx), static_cast<uint64_t>(iter));
                    } else {
                        std::this_thread::yield();
                    }
                }
            });
        }

        std::thread raw_harvester([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                if (auto* h = sup.grant_harvest_slot(0)) {
                    EXPECT_EQ(h->header.status, BankState::Harvested);
                    EXPECT_EQ(h->data[0], 0x5Au);
                    while (!sup.release_harvest_slot(0, h)) {
                        if (stop.load(std::memory_order_acquire)) {
                            // Ensure any acquired slot drains cleanly after leases clear.
                            std::this_thread::yield();
                            continue;
                        }
                        std::this_thread::yield();
                    }
                    raw_releases.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        });

        for (auto& t : bridges) {
            t.join();
        }
        stop.store(true, std::memory_order_release);
        pipeline.join();
        raw_harvester.join();

        EXPECT_GT(bridge_ops.load(), 0u);
        EXPECT_GT(produced.load(), 0u);
        (void)raw_releases.load();
        sup.reset();
    }
}
