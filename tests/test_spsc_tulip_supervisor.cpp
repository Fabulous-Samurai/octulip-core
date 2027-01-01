#include "include/octulip.hpp"
#include "supervisor/spsc_tulip_supervisor.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/epoch_guard.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <thread>
#include <type_traits>
#include <vector>

using octulip::core::BankPayload;
using octulip::core::BankState;
using octulip::core::POOL_COUNT;
using octulip::supervisor::SpscTulipSupervisor;

TEST(SpscTulipSupervisorTest, UninitializedAndInvalidPoolSafety) {
    SpscTulipSupervisor sup;
    EXPECT_FALSE(sup.is_arena_backed());
    EXPECT_EQ(sup.grant_feed_slot(0), nullptr);
    EXPECT_FALSE(sup.commit_feed(0, 16));
    EXPECT_EQ(sup.grant_grain_slot(0), nullptr);
    EXPECT_FALSE(sup.commit_grain(0));
    EXPECT_EQ(sup.grant_harvest_slot(0), nullptr);
    EXPECT_FALSE(sup.release_harvest_slot(0));

    ASSERT_TRUE(sup.initialize());
    EXPECT_EQ(sup.grant_feed_slot(POOL_COUNT), nullptr);
    EXPECT_FALSE(sup.commit_feed(POOL_COUNT, 16));
    EXPECT_EQ(sup.grant_grain_slot(POOL_COUNT), nullptr);
    EXPECT_FALSE(sup.commit_grain(POOL_COUNT));
    EXPECT_EQ(sup.grant_harvest_slot(POOL_COUNT), nullptr);
    EXPECT_FALSE(sup.release_harvest_slot(POOL_COUNT));
    EXPECT_FALSE(sup.initialize_in_arena(nullptr, 1024));
}

TEST(SpscTulipSupervisorTest, RejectsNullUndersizedAndMisalignedArena) {
    SpscTulipSupervisor sup;
    constexpr size_t kRequired = POOL_COUNT * 3 * sizeof(BankPayload);
    alignas(alignof(BankPayload)) std::vector<std::byte> storage(
        kRequired + alignof(BankPayload) * 2);
    const auto raw_addr = reinterpret_cast<std::uintptr_t>(storage.data());
    const size_t pad = (alignof(BankPayload) - (raw_addr % alignof(BankPayload))) %
                       alignof(BankPayload);
    std::byte* aligned_buf = storage.data() + pad;

    EXPECT_FALSE(sup.initialize_in_arena(nullptr, 1024));
    EXPECT_FALSE(sup.initialize_in_arena(aligned_buf, kRequired - 1));
    EXPECT_FALSE(sup.initialize_in_arena(aligned_buf + 1, kRequired));
    EXPECT_FALSE(sup.is_arena_backed());

    EXPECT_TRUE(sup.initialize_in_arena(aligned_buf, kRequired));
    EXPECT_TRUE(sup.is_arena_backed());
}

TEST(SpscTulipSupervisorTest, ArenaInitAndTooSmallRejection) {
    SpscTulipSupervisor sup;
    constexpr size_t kRequired = POOL_COUNT * 3 * sizeof(BankPayload);
    auto arena = std::make_unique<BankPayload[]>(POOL_COUNT * 3);

    EXPECT_FALSE(sup.initialize_in_arena(reinterpret_cast<std::byte*>(arena.get()), kRequired - 1));
    EXPECT_FALSE(sup.is_arena_backed());

    ASSERT_TRUE(sup.initialize_in_arena(reinterpret_cast<std::byte*>(arena.get()), kRequired));
    EXPECT_TRUE(sup.is_arena_backed());

    auto* p0 = sup.grant_feed_slot(0);
    ASSERT_NE(p0, nullptr);
    EXPECT_EQ(p0->header.status, BankState::Writing);
    EXPECT_TRUE(sup.commit_feed(0, 128));
    sup.reset();
    EXPECT_FALSE(sup.is_arena_backed());
    EXPECT_EQ(sup.grant_feed_slot(0), nullptr);
}

TEST(SpscTulipSupervisorTest, TripleBufferBackpressureAndWrapAround) {
    SpscTulipSupervisor sup;
    ASSERT_TRUE(sup.initialize());

    BankPayload* fed[3]{};
    for (int i = 0; i < 3; ++i) {
        fed[i] = sup.grant_feed_slot(2);
        ASSERT_NE(fed[i], nullptr);
        const uint64_t tag = 0x1000ULL + static_cast<uint64_t>(i);
        std::memcpy(fed[i]->data, &tag, sizeof(tag));
        ASSERT_TRUE(sup.commit_feed(2, sizeof(tag)));
    }
    // All 3 petals occupied -> 4th feed must observe backpressure.
    EXPECT_EQ(sup.grant_feed_slot(2), nullptr);

    // Drain slot 0 through grain -> harvest -> release.
    auto* g0 = sup.grant_grain_slot(2);
    ASSERT_EQ(g0, fed[0]);
    uint64_t tag0 = 0;
    std::memcpy(&tag0, g0->data, sizeof(tag0));
    EXPECT_EQ(tag0, 0x1000ULL);
    ASSERT_TRUE(sup.commit_grain(2));

    auto* h0 = sup.grant_harvest_slot(2);
    ASSERT_EQ(h0, fed[0]);
    ASSERT_TRUE(sup.release_harvest_slot(2));

    // Slot 0 is now free again (wrap-around).
    auto* wrapped = sup.grant_feed_slot(2);
    EXPECT_EQ(wrapped, fed[0]);
    ASSERT_TRUE(sup.commit_feed(2, 0));
}

TEST(SpscTulipSupervisorTest, ConcurrentThreeStageFifoIntegrity) {
    SpscTulipSupervisor sup;
    ASSERT_TRUE(sup.initialize());

    constexpr uint64_t kIterations = 100'000ULL;
    constexpr uint8_t kPool = 0;

    std::jthread feed([&]() {
        for (uint64_t seq = 1; seq <= kIterations; ++seq) {
            BankPayload* p = nullptr;
            while ((p = sup.grant_feed_slot(kPool)) == nullptr) {
                octulip::core::cpu_relax();
            }
            std::memcpy(p->data, &seq, sizeof(seq));
            ASSERT_TRUE(sup.commit_feed(kPool, static_cast<uint32_t>(sizeof(seq))));
        }
    });

    std::jthread grain([&]() {
        for (uint64_t seq = 1; seq <= kIterations; ++seq) {
            BankPayload* p = nullptr;
            while ((p = sup.grant_grain_slot(kPool)) == nullptr) {
                octulip::core::cpu_relax();
            }
            uint64_t got = 0;
            std::memcpy(&got, p->data, sizeof(got));
            EXPECT_EQ(got, seq);
            const uint64_t stamped = got ^ 0x5A5A5A5A5A5A5A5AULL;
            std::memcpy(p->data, &stamped, sizeof(stamped));
            ASSERT_TRUE(sup.commit_grain(kPool));
        }
    });

    std::jthread harvest([&]() {
        for (uint64_t seq = 1; seq <= kIterations; ++seq) {
            BankPayload* p = nullptr;
            while ((p = sup.grant_harvest_slot(kPool)) == nullptr) {
                octulip::core::cpu_relax();
            }
            uint64_t got = 0;
            std::memcpy(&got, p->data, sizeof(got));
            EXPECT_EQ(got, seq ^ 0x5A5A5A5A5A5A5A5AULL);
            ASSERT_TRUE(sup.release_harvest_slot(kPool));
        }
    });

    feed.join();
    grain.join();
    harvest.join();
}

TEST(SpscTulipSupervisorTest, UnifiedPolicyTraitsAndPointerCheckedOverloads) {
    static_assert(std::is_same_v<octulip::supervisor::OctahedralSupervisor<>,
                                 octulip::supervisor::SpscTulipSupervisor>);
    static_assert(std::is_same_v<
        octulip::supervisor::OctahedralSupervisor<octulip::supervisor::SupervisorMode::MultiOwner>,
        octulip::supervisor::OctahedralMemorySupervisor>);

    octulip::supervisor::OctahedralSupervisor<> sup;
    ASSERT_TRUE(sup.initialize());

    auto* p0 = sup.grant_feed_slot(1);
    ASSERT_NE(p0, nullptr);
    BankPayload wrong_bank{};
    EXPECT_FALSE(sup.commit_feed(1, &wrong_bank, 8));
    EXPECT_FALSE(sup.commit_feed(1, nullptr, 8));
    EXPECT_TRUE(sup.commit_feed(1, p0, 8));

    auto* g0 = sup.grant_grain_slot(1);
    ASSERT_EQ(g0, p0);
    EXPECT_FALSE(sup.commit_grain(1, &wrong_bank));
    EXPECT_TRUE(sup.commit_grain(1, g0));

    auto* h0 = sup.grant_harvest_slot(1);
    ASSERT_EQ(h0, p0);
    EXPECT_FALSE(sup.release_harvest_slot(1, &wrong_bank));
    EXPECT_TRUE(sup.release_harvest_slot(1, h0));
}

TEST(SpscTulipSupervisorTest, EpochGuardAndFastEngineEndToEnd) {
    octulip::FastEngine engine;
    ASSERT_TRUE(engine.init({.enable_crash_protection = false}));

    const uint64_t msg = 0xDEADBEEF12345678ULL;
    engine.push_packet(0, &msg, 1, 42);

    bool processed = false;
    engine.process_in_place(0, [&](BankPayload& bank) {
        uint64_t val = 0;
        std::memcpy(&val, bank.data, sizeof(val));
        EXPECT_EQ(val, msg);
        val ^= 0xFFULL;
        std::memcpy(bank.data, &val, sizeof(val));
        processed = true;
    });
    EXPECT_TRUE(processed);

    bool harvested = false;
    engine.harvest_packet(0, [&](const BankPayload& bank) {
        uint64_t val = 0;
        std::memcpy(&val, bank.data, sizeof(val));
        EXPECT_EQ(val, msg ^ 0xFFULL);
        harvested = true;
    });
    EXPECT_TRUE(harvested);

    const std::array<uint64_t, 4> batch{10, 20, 30, 40};
    ASSERT_EQ(engine.push_slab_batch<uint64_t>(3, batch, 7), batch.size());
    engine.process_in_place(3, [](BankPayload&) {});
    size_t seen = 0;
    engine.harvest_slab_batch<uint64_t>(3, [&](std::span<const uint64_t> items) {
        seen = items.size();
        ASSERT_EQ(seen, 4u);
        EXPECT_EQ(items[0], 10u);
        EXPECT_EQ(items[3], 40u);
    });
    EXPECT_EQ(seen, 4u);
}
