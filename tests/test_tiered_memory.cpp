#include "include/memory/tiered_memory.hpp"
#include "include/version.hpp"

#include <gtest/gtest.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <thread>
#include <utility>

#if defined(_WIN32)
  #include <windows.h>
#endif

namespace {

using namespace octulip::memory;

// Lightweight global allocation counter for hot-path zero-alloc proof
std::atomic<uint64_t> g_alloc_count{0};
std::atomic<bool>     g_track_alloc{false};

} // namespace

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
void* operator new(std::size_t size) {
    if (g_track_alloc.load(std::memory_order_relaxed)) {
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc{};
}

void operator delete(void* p) noexcept {
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}
#endif

// ---------------------------------------------------------------------------
// 1. CPN Guards & Constexpr Tier Policy Table
// ---------------------------------------------------------------------------
TEST(TieredMemory, CpnGuardsAndConstexprPolicy) {
    static_assert(tier_policy(TierTag::HotScratch).allows_cold == false);
    static_assert(tier_policy(TierTag::StaticAsset).allows_frozen == true);
    static_assert(!cpn_guard::can_hot_to_cold(TierTag::HotScratch, 1'000'000));
    static_assert(!cpn_guard::can_hot_to_cold(TierTag::ComputeIntermediate, 499));
    static_assert(cpn_guard::can_hot_to_cold(TierTag::ComputeIntermediate, 500));
    static_assert(cpn_guard::can_hot_to_cold(TierTag::TelemetryFrame, 250));
    static_assert(cpn_guard::can_hot_to_cold(TierTag::StaticAsset, 0));

    static_assert(!cpn_guard::can_cold_to_shield(84, 100));
    static_assert(cpn_guard::can_cold_to_shield(85, 100));
    static_assert(cpn_guard::can_cold_to_shield(95, 100));

    static_assert(!cpn_guard::can_seal_to_frozen(false, false));
    static_assert(cpn_guard::can_seal_to_frozen(true, false));
    static_assert(cpn_guard::can_seal_to_frozen(false, true));

    static_assert(!cpn_guard::can_reclaim_frozen(false, 0));
    static_assert(!cpn_guard::can_reclaim_frozen(true, 1));
    static_assert(cpn_guard::can_reclaim_frozen(true, 0));

    SUCCEED();
}

// ---------------------------------------------------------------------------
// 2. ColdArena Mission Grouping & O(1) Bulk Reclaim
// ---------------------------------------------------------------------------
TEST(TieredMemory, ColdArenaMissionGroupingAndBulkReclaim) {
    using TestCold = PagedBumpArena<1024, 8, 50, 64>;
    auto arena = std::make_unique<TestCold>();

    const TierBlockMeta m1{TierTag::ComputeIntermediate, 101, 1000};
    const TierBlockMeta m2{TierTag::TelemetryFrame,      202, 500};

    auto a1 = arena->allocate(m1, 256);
    auto a2 = arena->allocate(m1, 256);
    auto b1 = arena->allocate(m2, 256);

    ASSERT_TRUE(a1.accepted() && a2.accepted() && b1.accepted());
    EXPECT_EQ(a1.chunk_index, a2.chunk_index); // same mission grouped in same chunk
    EXPECT_NE(a1.chunk_index, b1.chunk_index); // distinct missions isolated
    EXPECT_FALSE(arena->shield_active());

    EXPECT_EQ(arena->reclaim_mission(101), 1u);
    EXPECT_EQ(arena->used_bytes(), 256u);
    EXPECT_EQ(arena->reclaim_mission(202), 1u);
    EXPECT_EQ(arena->used_bytes(), 0u);
    EXPECT_EQ(arena->persisted_count() + arena->dropped_count(), arena->sent_count());
}

// ---------------------------------------------------------------------------
// 3. %85 High-Watermark Buffer Shield (Zero Heap Alloc on Hot Path)
//    & Exact Loss Accounting (persisted + dropped == sent)
// ---------------------------------------------------------------------------
TEST(TieredMemory, BufferShieldZeroAllocAndExactAccounting) {
    using TestCold = PagedBumpArena<1024, 10, 50, 64>; // 10 KB main + 5 KB pre-reserved shield
    static_assert(TestCold::ShieldType::shield_percent() >= 35 &&
                  TestCold::ShieldType::shield_percent() <= 55);

    auto arena = std::make_unique<TestCold>();
    const TierBlockMeta meta{TierTag::TelemetryFrame, 7, 1000};
    const TierBlockMeta hot_only{TierTag::HotScratch, 7, 1000};

    g_alloc_count.store(0, std::memory_order_relaxed);
    g_track_alloc.store(true, std::memory_order_relaxed);

    // HotScratch is rejected deterministically by Hot -> Cold guard
    auto rejected = arena->allocate(hot_only, 64);
    EXPECT_FALSE(rejected.accepted());

    bool saw_shield = false;
    bool saw_drop   = false;
    // Push 20 x 1024B = 20 KB (> 10 KB main + 5 KB shield)
    for (int i = 0; i < 20; ++i) {
        auto r = arena->allocate(meta, 1024);
        if (r.accepted() && r.from_shield) saw_shield = true;
        if (!r.accepted()) saw_drop = true;
    }

    g_track_alloc.store(false, std::memory_order_relaxed);

    EXPECT_EQ(g_alloc_count.load(std::memory_order_relaxed), 0u)
        << "Hot-path Cold/Shield routing must perform ZERO heap allocations";
    EXPECT_TRUE(arena->shield_active());
    EXPECT_TRUE(saw_shield);
    EXPECT_TRUE(saw_drop);

    // Exact accounting invariant: persisted + dropped == sent
    EXPECT_EQ(arena->sent_count(), 21u);
    EXPECT_EQ(arena->persisted_count() + arena->dropped_count(), arena->sent_count());
}

// ---------------------------------------------------------------------------
// 4. FrozenArena READ_ONLY Protection + PipelineScoped vs ResidentPinned
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaReadOnlyAndLifetimePolicies) {
    FrozenArena<8> frozen;

    std::array<std::byte, 1024> payload{};
    std::memset(payload.data(), 0x5A, payload.size());

    const FrozenView* v_pipe = frozen.seal_and_publish(
        payload, 42, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
    const FrozenView* v_pin = frozen.seal_and_publish(
        payload, 42, TierTag::StaticAsset, FrozenLifetime::ResidentPinned);

    ASSERT_NE(v_pipe, nullptr);
    ASSERT_NE(v_pin, nullptr);
    EXPECT_TRUE(v_pipe->read_only_locked);
    EXPECT_TRUE(v_pin->read_only_locked);

#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION mbi{};
    ASSERT_NE(VirtualQuery(v_pipe->data, &mbi, sizeof(mbi)), 0u);
    EXPECT_EQ(mbi.Protect, static_cast<DWORD>(PAGE_READONLY));
    ASSERT_NE(VirtualQuery(v_pin->data, &mbi, sizeof(mbi)), 0u);
    EXPECT_EQ(mbi.Protect, static_cast<DWORD>(PAGE_READONLY));
#endif

    // Active reader blocks reclaim even after mission_done
    auto guard = frozen.acquire_view(v_pipe->slot_index);
    ASSERT_TRUE(static_cast<bool>(guard));
    EXPECT_EQ(guard.view()->as_span<uint8_t>()[0], 0x5Au);

    EXPECT_EQ(frozen.mark_mission_done(42), 1u); // Only PipelineScoped marked; ResidentPinned stays
    EXPECT_EQ(frozen.reclaim_completed(), 0u);   // Reader still active -> cannot reclaim!
    EXPECT_TRUE(frozen.is_slot_allocated(v_pipe->slot_index));
    EXPECT_TRUE(frozen.is_slot_allocated(v_pin->slot_index));

    // Reader releases -> PipelineScoped reclaimed in O(1), ResidentPinned remains pinned
    guard.release();
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(v_pipe->slot_index));
    EXPECT_TRUE(frozen.is_slot_allocated(v_pin->slot_index));

    // ResidentPinned only freed after explicit unpin()
    EXPECT_TRUE(frozen.unpin(v_pin->slot_index));
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(v_pin->slot_index));
}

// ---------------------------------------------------------------------------
// 5. FrozenEpochGuard RAII Scoping
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenEpochGuardReclaimsOnExit) {
    FrozenArena<8> frozen;
    const uint32_t free_before = frozen.free_slots();

    std::array<std::byte, 256> buf{};
    uint32_t slot_idx = UINT32_MAX;
    {
        FrozenEpochGuard<8> epoch(frozen, 99);
        const FrozenView* v = frozen.seal_and_publish(
            buf, 99, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
        ASSERT_NE(v, nullptr);
        slot_idx = v->slot_index;
        EXPECT_TRUE(frozen.is_slot_allocated(slot_idx));
    }

    EXPECT_FALSE(frozen.is_slot_allocated(slot_idx));
    EXPECT_EQ(frozen.free_slots(), free_before);
}

// ---------------------------------------------------------------------------
// 6. Runtime CPN Guard Edge Branches & Policy Table Values
// ---------------------------------------------------------------------------
TEST(TieredMemory, CpnGuardRuntimeBranchesAndPolicyTable) {
    const auto& hot = tier_policy(TierTag::HotScratch);
    EXPECT_FALSE(hot.allows_cold);
    EXPECT_FALSE(hot.allows_frozen);
    EXPECT_EQ(hot.cold_threshold_ns, UINT64_MAX);

    const auto& ci = tier_policy(TierTag::ComputeIntermediate);
    EXPECT_TRUE(ci.allows_cold);
    EXPECT_FALSE(ci.allows_frozen);
    EXPECT_EQ(ci.cold_threshold_ns, 500u);

    const auto& tel = tier_policy(TierTag::TelemetryFrame);
    EXPECT_TRUE(tel.allows_cold);
    EXPECT_TRUE(tel.allows_frozen);
    EXPECT_EQ(tel.cold_threshold_ns, 250u);

    const auto& asset = tier_policy(TierTag::StaticAsset);
    EXPECT_TRUE(asset.allows_cold);
    EXPECT_TRUE(asset.allows_frozen);
    EXPECT_EQ(asset.cold_threshold_ns, 0u);

    EXPECT_FALSE(cpn_guard::can_cold_to_shield(0, 0));
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(100, 0));
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(0, 100));

    EXPECT_FALSE(cpn_guard::can_seal_to_frozen(false, false));
    EXPECT_TRUE(cpn_guard::can_seal_to_frozen(false, true));

    EXPECT_FALSE(cpn_guard::can_reclaim_frozen(false, 0u));
    EXPECT_FALSE(cpn_guard::can_reclaim_frozen(false, 3u));
    EXPECT_FALSE(cpn_guard::can_reclaim_frozen(true, 1u));
    EXPECT_TRUE(cpn_guard::can_reclaim_frozen(true, 0u));

    EXPECT_FALSE(cpn_guard::can_hot_to_cold(TierTag::ComputeIntermediate, 499u));
    EXPECT_TRUE(cpn_guard::can_hot_to_cold(TierTag::ComputeIntermediate, 500u));
    EXPECT_FALSE(cpn_guard::can_hot_to_cold(TierTag::TelemetryFrame, 249u));
    EXPECT_TRUE(cpn_guard::can_hot_to_cold(TierTag::TelemetryFrame, 250u));
    EXPECT_FALSE(cpn_guard::can_hot_to_cold(TierTag::HotScratch, UINT64_MAX));
}

// ---------------------------------------------------------------------------
// 7. BufferShieldArena Standalone Bounds, Alignment & Reset
// ---------------------------------------------------------------------------
TEST(TieredMemory, BufferShieldArenaStandaloneAllocAndReset) {
    using Shield = BufferShieldArena<1000, 50, 64>;
    static_assert(Shield::kRawShieldBytes == 500);
    static_assert(Shield::capacity() == 512);

    Shield shield;
    EXPECT_EQ(Shield::capacity(), 512u);
    EXPECT_EQ(Shield::shield_percent(), 50u);
    EXPECT_FALSE(shield.is_active());
    EXPECT_EQ(shield.used_bytes(), 0u);

    EXPECT_EQ(shield.try_alloc(0), nullptr);
    EXPECT_EQ(shield.try_alloc(1, 0), nullptr);
    EXPECT_EQ(shield.try_alloc(1, 3), nullptr);
    EXPECT_EQ(shield.try_alloc(1, 6), nullptr);
    EXPECT_EQ(shield.used_bytes(), 0u);

    auto* p1 = shield.try_alloc(1);
    ASSERT_NE(p1, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p1) % 64u, 0u);
    EXPECT_EQ(shield.used_bytes(), 1u);

    auto* p2 = shield.try_alloc(1);
    ASSERT_NE(p2, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p2) % 64u, 0u);
    EXPECT_EQ(p2 - p1, 64);
    EXPECT_EQ(shield.used_bytes(), 65u);

    EXPECT_EQ(shield.try_alloc(1024), nullptr);
    EXPECT_EQ(shield.used_bytes(), 65u);

    shield.activate();
    EXPECT_TRUE(shield.is_active());

    shield.reset();
    EXPECT_FALSE(shield.is_active());
    EXPECT_EQ(shield.used_bytes(), 0u);

    auto* full = shield.try_alloc(512);
    ASSERT_NE(full, nullptr);
    EXPECT_EQ(shield.used_bytes(), 512u);
    EXPECT_EQ(shield.try_alloc(1), nullptr);
    EXPECT_EQ(shield.used_bytes(), 512u);

    shield.reset();
    auto* a32 = shield.try_alloc(1, 32);
    auto* b32 = shield.try_alloc(1, 32);
    ASSERT_NE(a32, nullptr);
    ASSERT_NE(b32, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(a32) % 32u, 0u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(b32) % 32u, 0u);
    EXPECT_EQ(b32 - a32, 32);
    EXPECT_EQ(shield.used_bytes(), 33u);
}

// ---------------------------------------------------------------------------
// 8. OS Page Helpers Edge Cases
// ---------------------------------------------------------------------------
TEST(TieredMemory, OsPageHelpersEdgeCases) {
    const std::size_t ps = os_page::page_size();
    ASSERT_GT(ps, 0u);

    EXPECT_EQ(os_page::align_to_page(0), 0u);
    EXPECT_EQ(os_page::align_to_page(1), ps);
    EXPECT_EQ(os_page::align_to_page(ps), ps);
    EXPECT_EQ(os_page::align_to_page(ps + 1), ps * 2);

    EXPECT_FALSE(os_page::set_read_only(nullptr, ps));
    EXPECT_FALSE(os_page::set_read_only(nullptr, 0));

    os_page::free_pages(nullptr, ps);
    os_page::free_pages(nullptr, 0);

    void* page = os_page::alloc_rw(ps);
    ASSERT_NE(page, nullptr);
    std::memset(page, 0x11, ps);
    EXPECT_FALSE(os_page::set_read_only(page, 0));
    EXPECT_TRUE(os_page::set_read_only(page, ps));
    os_page::free_pages(page, ps);
}

// ---------------------------------------------------------------------------
// 9. FrozenArena Bounds, Empty/Oversized Seal Guards & Invalid Handles
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaBoundsAndInvalidPolicies) {
    FrozenArena<4> frozen;
    ASSERT_EQ(frozen.free_slots(), 4u);
    EXPECT_EQ(frozen.active_mask(), 0u);

    EXPECT_FALSE(frozen.is_slot_allocated(0));
    EXPECT_FALSE(frozen.is_slot_allocated(4));
    EXPECT_FALSE(frozen.is_slot_allocated(UINT32_MAX));

    EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(4)));
    EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(0)));
    EXPECT_EQ(frozen.free_slots(), 4u);
    EXPECT_EQ(frozen.active_mask(), 0u);

    EXPECT_EQ(frozen.mark_mission_done(77), 0u);
    EXPECT_EQ(frozen.reclaim_completed(), 0u);
    EXPECT_FALSE(frozen.unpin(4));
    EXPECT_FALSE(frozen.unpin(0));

    std::array<std::byte, 64> data{};

    EXPECT_EQ(frozen.seal_and_publish(std::span<const std::byte>{}, 1,
                                      TierTag::TelemetryFrame,
                                      FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(data, 1, TierTag::HotScratch,
                                      FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(data, 1, TierTag::ComputeIntermediate,
                                      FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(std::span<const std::byte>{}, 1,
                                      TierTag::StaticAsset,
                                      FrozenLifetime::PipelineScoped, false),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(std::span<const std::byte>{}, 1,
                                      TierTag::StaticAsset,
                                      FrozenLifetime::PipelineScoped, true),
              nullptr);
    EXPECT_EQ(frozen.free_slots(), 4u);
    EXPECT_EQ(frozen.active_mask(), 0u);
}

// ---------------------------------------------------------------------------
// 10. FrozenArena Slot Capacity, Active Mask, Guard Moves & Reuse
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaCapacityMaskAndGuardMoves) {
    FrozenArena<4> frozen;
    std::array<std::byte, 16> buf{};
    std::memset(buf.data(), 0xAB, buf.size());

    std::array<const FrozenView*, 4> views{};
    std::array<uint32_t, 4> slots{};
    uint64_t last_epoch = 0;
    for (int i = 0; i < 4; ++i) {
        views[i] = frozen.seal_and_publish(buf, 1, TierTag::TelemetryFrame,
                                           FrozenLifetime::PipelineScoped);
        ASSERT_NE(views[i], nullptr);
        slots[i] = views[i]->slot_index;
        EXPECT_GT(views[i]->epoch, last_epoch);
        last_epoch = views[i]->epoch;
        EXPECT_TRUE(views[i]->read_only_locked);
        EXPECT_EQ(views[i]->size_bytes, buf.size());
        EXPECT_GE(views[i]->capacity_bytes, buf.size());
        EXPECT_EQ(views[i]->mission_id, 1u);
        EXPECT_TRUE(views[i]->tag == TierTag::TelemetryFrame);
        EXPECT_TRUE(views[i]->lifetime == FrozenLifetime::PipelineScoped);
        EXPECT_NE(frozen.active_mask() & (1ULL << slots[i]), 0ULL);
        EXPECT_TRUE(frozen.is_slot_allocated(slots[i]));
    }
    EXPECT_EQ(frozen.free_slots(), 0u);
    EXPECT_EQ(frozen.active_mask(), 0xFu);

    EXPECT_EQ(frozen.seal_and_publish(buf, 1, TierTag::TelemetryFrame,
                                     FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.free_slots(), 0u);

    EXPECT_EQ(frozen.mark_mission_done(999), 0u);
    EXPECT_EQ(frozen.active_mask(), 0xFu);
    EXPECT_FALSE(frozen.unpin(slots[0]));
    EXPECT_EQ(frozen.reclaim_completed(), 0u);

    {
        auto g1 = frozen.acquire_view(slots[0]);
        ASSERT_TRUE(static_cast<bool>(g1));
        EXPECT_EQ(g1.view()->as_span<uint8_t>().size(), 16u);
        EXPECT_EQ(static_cast<unsigned>(g1.view()->as_span<uint8_t>()[0]), 0xABu);

        FrozenArena<4>::ReadGuard def;
        EXPECT_FALSE(static_cast<bool>(def));
        EXPECT_EQ(def.view(), nullptr);
        def.release();

        FrozenArena<4>::ReadGuard g2(std::move(g1));
        EXPECT_TRUE(static_cast<bool>(g2));
        EXPECT_FALSE(static_cast<bool>(g1));

        FrozenArena<4>::ReadGuard g3;
        g3 = std::move(g2);
        EXPECT_TRUE(static_cast<bool>(g3));
        EXPECT_FALSE(static_cast<bool>(g2));

        auto& self_ref = g3;
        g3 = std::move(self_ref);
        EXPECT_TRUE(static_cast<bool>(g3));

        auto gb = frozen.acquire_view(slots[1]);
        ASSERT_TRUE(static_cast<bool>(gb));
        g3 = std::move(gb);
        EXPECT_EQ(g3.view(), views[1]);
        EXPECT_FALSE(static_cast<bool>(gb));

        g3.release();
        EXPECT_FALSE(static_cast<bool>(g3));
        g3.release();

        auto after = frozen.acquire_view(slots[1]);
        EXPECT_TRUE(static_cast<bool>(after));
        after.release();
    }

    EXPECT_EQ(frozen.mark_mission_done(1), 4u);
    EXPECT_EQ(frozen.active_mask(), 0u);
    for (uint32_t s : slots) {
        EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(s)));
    }
    EXPECT_EQ(frozen.mark_mission_done(1), 4u);

    EXPECT_EQ(frozen.reclaim_completed(), 4u);
    EXPECT_EQ(frozen.free_slots(), 4u);
    EXPECT_EQ(frozen.active_mask(), 0u);
    for (uint32_t s : slots) {
        EXPECT_FALSE(frozen.is_slot_allocated(s));
    }
    EXPECT_EQ(frozen.reclaim_completed(), 0u);
    EXPECT_EQ(frozen.mark_mission_done(1), 0u);
    EXPECT_FALSE(frozen.unpin(slots[0]));

    const FrozenView* reused = frozen.seal_and_publish(
        buf, 2, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
    ASSERT_NE(reused, nullptr);
    EXPECT_EQ(frozen.free_slots(), 3u);
    EXPECT_TRUE(frozen.is_slot_allocated(reused->slot_index));
}

// ---------------------------------------------------------------------------
// 11. FrozenArena ResidentPinned Unpin, Reader Blocking & EpochGuard
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaResidentPinnedUnpinAndEpochGuard) {
    FrozenArena<4> frozen;
    std::array<std::byte, 128> buf{};
    const uint32_t free_before = frozen.free_slots();

    const FrozenView* pinned = frozen.seal_and_publish(
        buf, 55, TierTag::StaticAsset, FrozenLifetime::ResidentPinned);
    ASSERT_NE(pinned, nullptr);
    const uint32_t pinned_slot = pinned->slot_index;

    EXPECT_EQ(frozen.mark_mission_done(55), 0u);
    EXPECT_TRUE(frozen.is_slot_allocated(pinned_slot));
    EXPECT_NE(frozen.active_mask() & (1ULL << pinned_slot), 0ULL);
    EXPECT_FALSE(frozen.unpin(4));
    EXPECT_FALSE(frozen.unpin(UINT32_MAX));

    {
        auto g = frozen.acquire_view(pinned_slot);
        EXPECT_TRUE(static_cast<bool>(g));
        g.release();
    }

    uint32_t pipeline_slot = UINT32_MAX;
    uint32_t pinned_slot2 = UINT32_MAX;
    {
        FrozenEpochGuard<4> epoch(frozen, 56);
        const FrozenView* vp = frozen.seal_and_publish(
            buf, 56, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
        const FrozenView* vr = frozen.seal_and_publish(
            buf, 56, TierTag::StaticAsset, FrozenLifetime::ResidentPinned);
        ASSERT_NE(vp, nullptr);
        ASSERT_NE(vr, nullptr);
        pipeline_slot = vp->slot_index;
        pinned_slot2 = vr->slot_index;
        EXPECT_FALSE(frozen.unpin(pipeline_slot));
    }

    EXPECT_FALSE(frozen.is_slot_allocated(pipeline_slot));
    EXPECT_TRUE(frozen.is_slot_allocated(pinned_slot));
    EXPECT_TRUE(frozen.is_slot_allocated(pinned_slot2));
    EXPECT_EQ(frozen.free_slots(), 2u);
    EXPECT_EQ(frozen.active_mask(),
              (1ULL << pinned_slot) | (1ULL << pinned_slot2));
    EXPECT_FALSE(frozen.unpin(pipeline_slot));

    auto blocker = frozen.acquire_view(pinned_slot);
    ASSERT_TRUE(static_cast<bool>(blocker));
    EXPECT_TRUE(frozen.unpin(pinned_slot));
    EXPECT_EQ(frozen.active_mask() & (1ULL << pinned_slot), 0ULL);
    EXPECT_EQ(frozen.reclaim_completed(), 0u);
    EXPECT_TRUE(frozen.is_slot_allocated(pinned_slot));
    blocker.release();
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(pinned_slot));
    EXPECT_EQ(frozen.free_slots(), 3u);

    EXPECT_TRUE(frozen.unpin(pinned_slot2));
    EXPECT_TRUE(frozen.unpin(pinned_slot2));
    EXPECT_EQ(frozen.active_mask(), 0u);
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(pinned_slot2));
    EXPECT_EQ(frozen.free_slots(), free_before);
    EXPECT_FALSE(frozen.unpin(pinned_slot2));
    EXPECT_EQ(frozen.reclaim_completed(), 0u);
}

// ---------------------------------------------------------------------------
// 12. FrozenArena Destructor Releases Live Slots
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaDestructorReleasesLiveSlots) {
    {
        FrozenArena<2> frozen;
        std::array<std::byte, 4096> buf{};
        ASSERT_NE(frozen.seal_and_publish(buf, 1, TierTag::StaticAsset,
                                          FrozenLifetime::PipelineScoped),
                  nullptr);
        ASSERT_NE(frozen.seal_and_publish(buf, 2, TierTag::StaticAsset,
                                          FrozenLifetime::ResidentPinned),
                  nullptr);
        EXPECT_EQ(frozen.free_slots(), 0u);
    }
    SUCCEED();
}

// ---------------------------------------------------------------------------
// 13. PagedBumpArena Thresholds, Invalid Args & Alignment Padding
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaThresholdsAndInvalidArguments) {
    using Arena = PagedBumpArena<1024, 4, 50, 64>;
    Arena arena;
    const TierBlockMeta meta{TierTag::StaticAsset, 1, 0};

    EXPECT_EQ(Arena::total_capacity(), 4096u);
    EXPECT_EQ(arena.total_capacity(), 4096u);
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_EQ(arena.sent_count(), 0u);
    EXPECT_EQ(arena.persisted_count(), 0u);
    EXPECT_EQ(arena.dropped_count(), 0u);
    EXPECT_FALSE(arena.shield_active());
    EXPECT_EQ(arena.shield().used_bytes(), 0u);

    auto invalid = arena.allocate(meta, 0);
    EXPECT_FALSE(invalid.accepted());
    EXPECT_EQ(invalid.ptr, nullptr);
    EXPECT_EQ(invalid.chunk_index, UINT32_MAX);
    EXPECT_FALSE(invalid.from_shield);

    EXPECT_FALSE(arena.allocate(meta, 64, 0).accepted());
    EXPECT_FALSE(arena.allocate(meta, 64, 3).accepted());
    EXPECT_FALSE(arena.allocate(TierBlockMeta{TierTag::HotScratch, 1, 1'000'000}, 64).accepted());
    EXPECT_FALSE(arena.allocate(TierBlockMeta{TierTag::ComputeIntermediate, 1, 499}, 64).accepted());
    EXPECT_FALSE(arena.allocate(TierBlockMeta{TierTag::TelemetryFrame, 1, 249}, 64).accepted());
    EXPECT_EQ(arena.dropped_count(), 6u);
    EXPECT_EQ(arena.persisted_count(), 0u);
    EXPECT_EQ(arena.used_bytes(), 0u);

    EXPECT_TRUE(arena.allocate(TierBlockMeta{TierTag::ComputeIntermediate, 1, 500}, 64).accepted());
    EXPECT_TRUE(arena.allocate(TierBlockMeta{TierTag::TelemetryFrame, 2, 250}, 64).accepted());
    EXPECT_TRUE(arena.allocate(TierBlockMeta{TierTag::StaticAsset, 3, 0}, 64).accepted());
    EXPECT_EQ(arena.persisted_count(), 3u);
    EXPECT_EQ(arena.sent_count(), 9u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());

    arena.reset_all();
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_FALSE(arena.shield_active());

    const TierBlockMeta pad{TierTag::StaticAsset, 42, 0};
    auto p1 = arena.allocate(pad, 1, 64);
    ASSERT_TRUE(p1.accepted());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p1.ptr) % 64u, 0u);
    EXPECT_EQ(arena.used_bytes(), 1u);

    auto p2 = arena.allocate(pad, 1, 64);
    ASSERT_TRUE(p2.accepted());
    EXPECT_EQ(p2.chunk_index, p1.chunk_index);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p2.ptr) % 64u, 0u);
    EXPECT_EQ(p2.ptr - p1.ptr, 64);
    EXPECT_EQ(arena.used_bytes(), 65u);

    auto p3 = arena.allocate(pad, 1, 32);
    ASSERT_TRUE(p3.accepted());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p3.ptr) % 32u, 0u);
    EXPECT_EQ(arena.used_bytes(), 97u);
}

// ---------------------------------------------------------------------------
// 14. PagedBumpArena Chunk Growth, Counters & Idempotent Reclaim
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaChunkGrowthCountersAndIdempotentReclaim) {
    using Arena = PagedBumpArena<1024, 4, 50, 64>;
    Arena arena;
    const TierBlockMeta m{TierTag::TelemetryFrame, 101, 500};

    auto a = arena.allocate(m, 512);
    auto b = arena.allocate(m, 512);
    ASSERT_TRUE(a.accepted());
    ASSERT_TRUE(b.accepted());
    EXPECT_EQ(a.chunk_index, b.chunk_index);
    EXPECT_EQ(arena.used_bytes(), 1024u);

    auto c = arena.allocate(m, 512);
    ASSERT_TRUE(c.accepted());
    EXPECT_NE(c.chunk_index, a.chunk_index);
    EXPECT_EQ(arena.used_bytes(), 1536u);

    EXPECT_EQ(arena.reclaim_mission(999), 0u);
    EXPECT_EQ(arena.used_bytes(), 1536u);

    EXPECT_EQ(arena.reclaim_mission(101), 2u);
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_EQ(arena.reclaim_mission(101), 0u);
    EXPECT_EQ(arena.sent_count(), 3u);
    EXPECT_EQ(arena.persisted_count(), 3u);
    EXPECT_EQ(arena.dropped_count(), 0u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());

    auto z = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 0, 0}, 64);
    ASSERT_TRUE(z.accepted());
    EXPECT_EQ(arena.used_bytes(), 64u);
    EXPECT_EQ(arena.reclaim_mission(0), 1u);
    EXPECT_EQ(arena.used_bytes(), 0u);

    ASSERT_TRUE(arena.allocate(m, 128).accepted());
    arena.reset_all();
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_FALSE(arena.shield_active());
    EXPECT_EQ(arena.shield().used_bytes(), 0u);

    auto again = arena.allocate(m, 128);
    ASSERT_TRUE(again.accepted());
    EXPECT_EQ(arena.used_bytes(), 128u);
}

// ---------------------------------------------------------------------------
// 15. PagedBumpArena HWM Activation, Shield Reset & Routing Transitions
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaHighWatermarkActivationAndShieldReset) {
    using Arena = PagedBumpArena<1024, 2, 50, 64>;
    Arena arena;
    const void* shield_ptr = static_cast<const void*>(&arena.shield());
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    const TierBlockMeta m{TierTag::StaticAsset, 1, 0};
    auto r1 = arena.allocate(m, 1024);
    ASSERT_TRUE(r1.accepted());
    EXPECT_FALSE(r1.from_shield);
    EXPECT_EQ(r1.chunk_index, 0u);
    EXPECT_FALSE(arena.shield_active());

    auto r2 = arena.allocate(m, 1024);
    ASSERT_TRUE(r2.accepted());
    EXPECT_FALSE(r2.from_shield);
    EXPECT_EQ(r2.chunk_index, 1u);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(arena.shield().used_bytes(), 0u);
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    EXPECT_EQ(arena.reclaim_mission(1), 2u);
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_FALSE(arena.shield_active());
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    const TierBlockMeta m5{TierTag::TelemetryFrame, 5, 500};
    for (int i = 0; i < 4; ++i) {
        auto r = arena.allocate(m5, 512);
        ASSERT_TRUE(r.accepted());
        EXPECT_FALSE(r.from_shield);
    }
    EXPECT_EQ(arena.used_bytes(), 2048u);
    EXPECT_FALSE(arena.shield_active());

    auto r5 = arena.allocate(m5, 512);
    ASSERT_TRUE(r5.accepted());
    EXPECT_TRUE(r5.from_shield);
    EXPECT_EQ(r5.chunk_index, UINT32_MAX);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
    EXPECT_EQ(arena.shield().used_bytes(), 512u);

    auto r6 = arena.allocate(m5, 1024);
    EXPECT_FALSE(r6.accepted());
    EXPECT_EQ(arena.shield().used_bytes(), 512u);
    EXPECT_EQ(arena.dropped_count(), 1u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());

    EXPECT_EQ(arena.reclaim_mission(5), 2u);
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_FALSE(arena.shield_active());
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
    EXPECT_EQ(arena.shield().used_bytes(), 0u);

    arena.reset_all();
    EXPECT_FALSE(arena.shield_active());
    EXPECT_EQ(arena.shield().used_bytes(), 0u);
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
}

// ---------------------------------------------------------------------------
// 16. PagedBumpArena Reclaim Reset Guard While Main Remains Above HWM
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaReclaimKeepsShieldWhenMainStillAboveHwm) {
    using Arena = PagedBumpArena<1024, 8, 50, 64>;
    Arena arena;
    const void* shield_ptr = static_cast<const void*>(&arena.shield());

    auto small = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 1, 0}, 100);
    ASSERT_TRUE(small.accepted());
    for (uint32_t mission = 2; mission <= 8; ++mission) {
        auto r = arena.allocate(TierBlockMeta{TierTag::StaticAsset, mission, 0}, 1024);
        ASSERT_TRUE(r.accepted());
    }
    EXPECT_EQ(arena.used_bytes(), 100u + 7u * 1024u);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(arena.shield().used_bytes(), 0u);

    EXPECT_EQ(arena.reclaim_mission(1), 1u);
    EXPECT_EQ(arena.used_bytes(), 7u * 1024u);
    EXPECT_TRUE(cpn_guard::can_cold_to_shield(arena.used_bytes(), Arena::total_capacity()));
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    arena.reset_all();
    EXPECT_FALSE(arena.shield_active());
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
}

// ---------------------------------------------------------------------------
// 17. PagedBumpArena Full Main Fallback & Both-Exhausted Eviction
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaFullMainFallbackAndBothExhaustedEviction) {
    using Arena = PagedBumpArena<1024, 4, 50, 64>;
    Arena arena;
    const void* shield_ptr = static_cast<const void*>(&arena.shield());

    for (uint32_t mission = 1; mission <= 4; ++mission) {
        auto r = arena.allocate(TierBlockMeta{TierTag::StaticAsset, mission, 0}, 1);
        ASSERT_TRUE(r.accepted());
        EXPECT_FALSE(r.from_shield);
    }
    EXPECT_EQ(arena.used_bytes(), 4u);
    EXPECT_FALSE(arena.shield_active());
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(arena.used_bytes(), Arena::total_capacity()));

    auto s1 = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 5, 0}, 1);
    ASSERT_TRUE(s1.accepted());
    EXPECT_TRUE(s1.from_shield);
    EXPECT_EQ(s1.chunk_index, UINT32_MAX);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
    EXPECT_EQ(arena.shield().used_bytes(), 1u);

    auto s2 = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 5, 0}, 1024);
    ASSERT_TRUE(s2.accepted());
    EXPECT_TRUE(s2.from_shield);
    EXPECT_EQ(arena.shield().used_bytes(), 1088u);

    auto dropped1 = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 6, 0}, 1024);
    EXPECT_FALSE(dropped1.accepted());
    EXPECT_EQ(dropped1.chunk_index, UINT32_MAX);

    auto dropped2 = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 6, 0}, 2048);
    EXPECT_FALSE(dropped2.accepted());
    EXPECT_EQ(arena.shield().used_bytes(), 1088u);
    EXPECT_EQ(arena.dropped_count(), 2u);
    EXPECT_EQ(arena.persisted_count(), 6u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());

    EXPECT_EQ(arena.reclaim_mission(1), 1u);
    EXPECT_EQ(arena.used_bytes(), 3u);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    auto reused = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 7, 0}, 16);
    ASSERT_TRUE(reused.accepted());
    EXPECT_FALSE(reused.from_shield);
    EXPECT_EQ(reused.chunk_index, 0u);
    EXPECT_EQ(arena.used_bytes(), 19u);

    arena.reset_all();
    EXPECT_FALSE(arena.shield_active());
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_EQ(arena.shield().used_bytes(), 0u);
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
}

// ---------------------------------------------------------------------------
// 18. PagedBumpArena Oversized-Chunk Spill & Active-Shield Drop Path
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaOversizedChunkSpillsToShield) {
    using Arena = PagedBumpArena<1024, 4, 50, 64>;
    Arena arena;
    const void* shield_ptr = static_cast<const void*>(&arena.shield());

    auto spilled = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 9, 0}, 2048);
    ASSERT_TRUE(spilled.accepted());
    EXPECT_TRUE(spilled.from_shield);
    EXPECT_EQ(spilled.chunk_index, UINT32_MAX);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
    EXPECT_EQ(arena.shield().used_bytes(), 2048u);
    EXPECT_EQ(arena.used_bytes(), 0u);

    auto normal = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 9, 0}, 64);
    ASSERT_TRUE(normal.accepted());
    EXPECT_FALSE(normal.from_shield);
    EXPECT_EQ(normal.chunk_index, 0u);
    EXPECT_EQ(arena.used_bytes(), 64u);

    auto too_big = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 10, 0}, 4096);
    EXPECT_FALSE(too_big.accepted());
    EXPECT_EQ(too_big.chunk_index, UINT32_MAX);
    EXPECT_EQ(arena.dropped_count(), 1u);
    EXPECT_EQ(arena.persisted_count(), 2u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());
}

// ---------------------------------------------------------------------------
// 19. CPN Guard & OS Page Zero/Unaligned Edges
// ---------------------------------------------------------------------------
TEST(TieredMemory, CpnGuardAndOsPageZeroAndUnalignedEdges) {
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(0, 0));
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(85, 0));
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(0, 1));
    EXPECT_FALSE(cpn_guard::can_cold_to_shield(849, 1000));
    EXPECT_TRUE(cpn_guard::can_cold_to_shield(850, 1000));

    EXPECT_TRUE(cpn_guard::can_hot_to_cold(TierTag::StaticAsset, 0));
    EXPECT_FALSE(cpn_guard::can_hot_to_cold(TierTag::TelemetryFrame, 0));
    EXPECT_FALSE(cpn_guard::can_hot_to_cold(TierTag::ComputeIntermediate, 0));

    const std::size_t ps = os_page::page_size();
    ASSERT_GT(ps, 1u);
    EXPECT_EQ(os_page::align_to_page(ps - 1), ps);
    EXPECT_EQ(os_page::align_to_page(ps * 2 - 1), ps * 2);
    EXPECT_EQ(os_page::align_to_page(ps * 2), ps * 2);

    EXPECT_EQ(os_page::alloc_rw(0), nullptr);
    EXPECT_FALSE(os_page::set_read_only(nullptr, 0));
    os_page::free_pages(nullptr, 0);
}

// ---------------------------------------------------------------------------
// 20. BufferShieldArena Alignment Overflow, Exact Fit, Reset & Destroy
// ---------------------------------------------------------------------------
TEST(TieredMemory, BufferShieldArenaAlignmentOverflowResetAndDestroy) {
    using Shield = BufferShieldArena<1000, 50, 64>;
    Shield shield;
    EXPECT_EQ(Shield::capacity(), 512u);

    ASSERT_NE(shield.try_alloc(64), nullptr);
    EXPECT_EQ(shield.used_bytes(), 64u);
    EXPECT_EQ(shield.try_alloc(1, 1024), nullptr);
    EXPECT_EQ(shield.used_bytes(), 64u);

    shield.activate();
    EXPECT_TRUE(shield.is_active());
    shield.reset();
    EXPECT_FALSE(shield.is_active());
    EXPECT_EQ(shield.used_bytes(), 0u);

    auto* p = shield.try_alloc(1, 32);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 32u, 0u);
    EXPECT_EQ(shield.used_bytes(), 1u);

    auto* q = shield.try_alloc(1, 64);
    ASSERT_NE(q, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(q) % 64u, 0u);
    EXPECT_EQ(q - p, 64);
    EXPECT_EQ(shield.used_bytes(), 65u);

    auto* exact = shield.try_alloc(384, 64);
    ASSERT_NE(exact, nullptr);
    EXPECT_EQ(shield.used_bytes(), 512u);
    EXPECT_EQ(shield.try_alloc(1, 64), nullptr);
    EXPECT_EQ(shield.used_bytes(), 512u);

    {
        Shield temp;
        EXPECT_NE(temp.try_alloc(8, 32), nullptr);
    }
    SUCCEED();
}

// ---------------------------------------------------------------------------
// 21. FrozenArena & FrozenEpochGuard Active/Idle/Multi-Epoch/Double-Freeze
// ---------------------------------------------------------------------------
TEST(TieredMemory, FrozenArenaEpochActiveIdleMultipleAndDoubleFreeze) {
    FrozenArena<4> frozen;
    std::array<std::byte, 64> payload{};
    std::memset(payload.data(), 0x3C, payload.size());
    const uint32_t free_base = frozen.free_slots();

    {
        FrozenEpochGuard<4> idle(frozen, 123);
        (void)idle;
        EXPECT_EQ(frozen.free_slots(), free_base);
    }
    EXPECT_EQ(frozen.free_slots(), free_base);
    EXPECT_EQ(frozen.active_mask(), 0u);

    uint32_t s1 = UINT32_MAX, s2 = UINT32_MAX, s3 = UINT32_MAX;
    {
        FrozenEpochGuard<4> outer(frozen, 200);
        const FrozenView* v1 = frozen.seal_and_publish(
            payload, 200, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped, true);
        const FrozenView* v2 = frozen.seal_and_publish(
            payload, 200, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
        ASSERT_NE(v1, nullptr);
        ASSERT_NE(v2, nullptr);
        s1 = v1->slot_index;
        s2 = v2->slot_index;
        EXPECT_TRUE(v1->read_only_locked);
        EXPECT_GT(v2->epoch, v1->epoch);

        {
            FrozenEpochGuard<4> inner(frozen, 201);
            const FrozenView* v3 = frozen.seal_and_publish(
                payload, 201, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
            ASSERT_NE(v3, nullptr);
            s3 = v3->slot_index;
            EXPECT_EQ(frozen.reclaim_completed(), 0u);
        }
        EXPECT_FALSE(frozen.is_slot_allocated(s3));
        EXPECT_TRUE(frozen.is_slot_allocated(s1));
        EXPECT_TRUE(frozen.is_slot_allocated(s2));
        EXPECT_EQ(frozen.free_slots(), free_base - 2u);
    }
    EXPECT_FALSE(frozen.is_slot_allocated(s1));
    EXPECT_FALSE(frozen.is_slot_allocated(s2));
    EXPECT_EQ(frozen.free_slots(), free_base);
    EXPECT_EQ(frozen.active_mask(), 0u);

    {
        FrozenEpochGuard<4> epoch(frozen, 300);
        const FrozenView* a = frozen.seal_and_publish(
            payload, 300, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
        const FrozenView* b = frozen.seal_and_publish(
            payload, 300, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
        ASSERT_NE(a, nullptr);
        ASSERT_NE(b, nullptr);
        EXPECT_NE(a->slot_index, b->slot_index);
        EXPECT_EQ(frozen.mark_mission_done(300), 2u);
        EXPECT_EQ(frozen.reclaim_completed(), 2u);
    }
    EXPECT_EQ(frozen.free_slots(), free_base);
    EXPECT_EQ(frozen.active_mask(), 0u);
}

// ---------------------------------------------------------------------------
// 22. ReadGuard Empty, Valid, Move-Assign & Self-Move Refcount Semantics
// ---------------------------------------------------------------------------
TEST(TieredMemory, ReadGuardEmptyValidMoveAssignAndSelfMove) {
    FrozenArena<2> frozen;
    std::array<std::byte, 32> buf{};
    const FrozenView* v0 = frozen.seal_and_publish(
        buf, 10, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
    const FrozenView* v1 = frozen.seal_and_publish(
        buf, 10, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
    ASSERT_NE(v0, nullptr);
    ASSERT_NE(v1, nullptr);
    const uint32_t idx0 = v0->slot_index;
    const uint32_t idx1 = v1->slot_index;

    FrozenArena<2>::ReadGuard empty;
    EXPECT_FALSE(static_cast<bool>(empty));
    EXPECT_EQ(empty.view(), nullptr);
    empty.release();
    auto& empty_self = empty;
    empty = std::move(empty_self);
    EXPECT_FALSE(static_cast<bool>(empty));

    auto g0 = frozen.acquire_view(idx0);
    auto g1 = frozen.acquire_view(idx1);
    ASSERT_TRUE(static_cast<bool>(g0));
    ASSERT_TRUE(static_cast<bool>(g1));
    EXPECT_EQ(g0.view(), v0);
    EXPECT_EQ(g1.view(), v1);

    EXPECT_EQ(frozen.mark_mission_done(10), 2u);
    EXPECT_EQ(frozen.reclaim_completed(), 0u);

    g0 = std::move(g1);
    EXPECT_FALSE(static_cast<bool>(g1));
    EXPECT_EQ(g0.view(), v1);
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(idx0));
    EXPECT_TRUE(frozen.is_slot_allocated(idx1));

    auto& self = g0;
    g0 = std::move(self);
    EXPECT_TRUE(static_cast<bool>(g0));
    EXPECT_EQ(frozen.reclaim_completed(), 0u);

    FrozenArena<2>::ReadGuard g2(std::move(g0));
    EXPECT_TRUE(static_cast<bool>(g2));
    EXPECT_FALSE(static_cast<bool>(g0));
    EXPECT_EQ(frozen.reclaim_completed(), 0u);
    g2.release();
    EXPECT_FALSE(static_cast<bool>(g2));
    EXPECT_EQ(frozen.reclaim_completed(), 1u);
    EXPECT_FALSE(frozen.is_slot_allocated(idx1));
    EXPECT_EQ(frozen.free_slots(), 2u);
}

// ---------------------------------------------------------------------------
// 23. PagedBumpArena Multi-Chunk Growth, HWM Activation & Oversized Drop
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaMultiChunkGrowthHwmAndOversizedFailure) {
    using Arena = PagedBumpArena<1024, 4, 50, 64>;
    static_assert(Arena::total_capacity() == 4096);
    static_assert(Arena::ShieldType::capacity() == 2048);

    Arena arena;
    const void* shield_ptr = static_cast<const void*>(&arena.shield());
    EXPECT_EQ(arena.total_capacity(), 4096u);

    for (uint32_t m = 1; m <= 3; ++m) {
        auto r = arena.allocate(TierBlockMeta{TierTag::StaticAsset, m, 0}, 1024);
        ASSERT_TRUE(r.accepted());
        EXPECT_FALSE(r.from_shield);
        EXPECT_EQ(r.chunk_index, m - 1u);
        EXPECT_FALSE(arena.shield_active());
    }
    EXPECT_EQ(arena.used_bytes(), 3072u);

    auto fourth = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 4, 0}, 1024);
    ASSERT_TRUE(fourth.accepted());
    EXPECT_FALSE(fourth.from_shield);
    EXPECT_EQ(fourth.chunk_index, 3u);
    EXPECT_EQ(arena.used_bytes(), 4096u);
    EXPECT_TRUE(arena.shield_active());
    EXPECT_EQ(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);

    auto fifth = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 5, 0}, 1024);
    ASSERT_TRUE(fifth.accepted());
    EXPECT_TRUE(fifth.from_shield);
    EXPECT_EQ(fifth.chunk_index, UINT32_MAX);
    EXPECT_EQ(arena.shield().used_bytes(), 1024u);
    EXPECT_EQ(arena.used_bytes(), 4096u);

    auto oversized = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 9, 0}, 8192);
    EXPECT_FALSE(oversized.accepted());
    EXPECT_EQ(oversized.ptr, nullptr);
    EXPECT_EQ(oversized.chunk_index, UINT32_MAX);
    EXPECT_FALSE(oversized.from_shield);
    EXPECT_EQ(arena.shield().used_bytes(), 1024u);
    EXPECT_EQ(arena.dropped_count(), 1u);
    EXPECT_EQ(arena.persisted_count(), 5u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());

    arena.reset_all();
    EXPECT_FALSE(arena.shield_active());
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_EQ(arena.shield().used_bytes(), 0u);
    EXPECT_NE(static_cast<const void*>(arena.active_route_ptr()), shield_ptr);
}

// ---------------------------------------------------------------------------
// 24. PagedBumpArena Alignment Padding & Reclaim-vs-Reset Semantics
// ---------------------------------------------------------------------------
TEST(TieredMemory, PagedBumpArenaAlignmentPaddingAndMissionReclaimVsReset) {
    using Arena = PagedBumpArena<1024, 2, 50, 64>;
    Arena arena;
    const TierBlockMeta m{TierTag::TelemetryFrame, 77, 500};

    auto p1 = arena.allocate(m, 1, 64);
    ASSERT_TRUE(p1.accepted());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p1.ptr) % 64u, 0u);
    EXPECT_EQ(arena.used_bytes(), 1u);

    auto p2 = arena.allocate(m, 1, 32);
    ASSERT_TRUE(p2.accepted());
    EXPECT_EQ(p2.chunk_index, p1.chunk_index);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p2.ptr) % 32u, 0u);
    EXPECT_EQ(p2.ptr - p1.ptr, 32);
    EXPECT_EQ(arena.used_bytes(), 33u);

    auto p3 = arena.allocate(m, 1, 64);
    ASSERT_TRUE(p3.accepted());
    EXPECT_EQ(p3.chunk_index, p1.chunk_index);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(p3.ptr) % 64u, 0u);
    EXPECT_EQ(p3.ptr - p2.ptr, 32);
    EXPECT_EQ(arena.used_bytes(), 65u);

    auto other = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 88, 0}, 128);
    ASSERT_TRUE(other.accepted());
    EXPECT_NE(other.chunk_index, p1.chunk_index);
    EXPECT_EQ(arena.used_bytes(), 193u);

    EXPECT_EQ(arena.reclaim_mission(77), 1u);
    EXPECT_EQ(arena.used_bytes(), 128u);
    EXPECT_EQ(arena.reclaim_mission(77), 0u);

    arena.reset_all();
    EXPECT_EQ(arena.used_bytes(), 0u);
    EXPECT_FALSE(arena.shield_active());
    auto reused = arena.allocate(TierBlockMeta{TierTag::StaticAsset, 88, 0}, 64);
    ASSERT_TRUE(reused.accepted());
    EXPECT_EQ(reused.chunk_index, 0u);
    EXPECT_EQ(arena.used_bytes(), 64u);
}

namespace {

using Paged8  = PagedBumpArena<1024, 8, 50, 64>;
using Paged10 = PagedBumpArena<1024, 10, 50, 64>;
using Paged4  = PagedBumpArena<1024, 4, 50, 64>;
using Paged2  = PagedBumpArena<1024, 2, 50, 64>;

template <typename Arena>
void exercisePagedGuardAndBumpBranches() {
    constexpr std::size_t kChunk = Arena::kChunkBytes;
    const TierBlockMeta ok{TierTag::StaticAsset, 1, 0};

    {
        Arena a;
        EXPECT_FALSE(a.allocate(TierBlockMeta{TierTag::HotScratch, 1, 1'000'000}, 64).accepted());
        EXPECT_FALSE(a.allocate(TierBlockMeta{TierTag::TelemetryFrame, 1, 249}, 64).accepted());
        EXPECT_FALSE(a.allocate(ok, 0).accepted());
        EXPECT_FALSE(a.allocate(ok, 64, 0).accepted());
        EXPECT_FALSE(a.allocate(ok, 64, 3).accepted());
        EXPECT_FALSE(a.allocate(ok, 64, 6).accepted());
    }

    {
        Arena a;
        TierBlockMeta m1{TierTag::StaticAsset, 11, 0};
        TierBlockMeta m2{TierTag::StaticAsset, 22, 0};
        auto r1 = a.allocate(m1, 64);
        auto r2 = a.allocate(m1, 64);
        auto r3 = a.allocate(m2, 64);
        ASSERT_TRUE(r1.accepted());
        ASSERT_TRUE(r2.accepted());
        ASSERT_TRUE(r3.accepted());
        EXPECT_EQ(r1.chunk_index, r2.chunk_index);
        EXPECT_NE(r3.chunk_index, r1.chunk_index);

        auto big = a.allocate(m1, kChunk);
        ASSERT_TRUE(big.accepted());
        EXPECT_NE(big.chunk_index, r1.chunk_index);
    }

    {
        Arena a;
        TierBlockMeta m1{TierTag::StaticAsset, 33, 0};
        ASSERT_TRUE(a.allocate(m1, 64).accepted());
        auto aligned = a.allocate(m1, 1, 2 * kChunk);
        ASSERT_TRUE(aligned.accepted());
        EXPECT_EQ(aligned.chunk_index, 1u);
    }

    {
        Arena a;
        (void)a.allocate(TierBlockMeta{TierTag::StaticAsset, 44, 0}, kChunk + 1);
    }
}

template <typename Arena>
void exercisePagedHwmAndFallbackBranches() {
    constexpr std::size_t kChunk     = Arena::kChunkBytes;
    constexpr std::size_t kNum       = Arena::kNumChunks;
    constexpr std::size_t kTotal     = Arena::kTotalCapacity;
    constexpr std::size_t kShieldCap = Arena::ShieldType::capacity();
    using ShieldT = typename Arena::ShieldType;

    {
        Arena a;
        auto& sh = const_cast<ShieldT&>(a.shield());
        EXPECT_EQ(sh.try_alloc(0), nullptr);
        EXPECT_EQ(sh.try_alloc(1, 0), nullptr);
        EXPECT_EQ(sh.try_alloc(1, 3), nullptr);
        EXPECT_EQ(sh.try_alloc(1, 6), nullptr);
        void* p = sh.try_alloc(1, 64);
        ASSERT_NE(p, nullptr);
        std::size_t big_align = 1;
        while (big_align <= kShieldCap) big_align <<= 1;
        EXPECT_EQ(sh.try_alloc(1, big_align), nullptr);
        sh.reset();
        EXPECT_EQ(sh.try_alloc(kShieldCap + 1, 64), nullptr);
        sh.reset();
        ASSERT_NE(sh.try_alloc(kShieldCap, 64), nullptr);
        EXPECT_EQ(sh.try_alloc(1, 64), nullptr);
    }

    {
        Arena a;
        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(100 + i), 0},
                kChunk);
            ASSERT_TRUE(r.accepted());
            EXPECT_FALSE(r.from_shield);
            EXPECT_NE(r.chunk_index, UINT32_MAX);
            if (a.shield_active()) break;
        }
        ASSERT_TRUE(a.shield_active());

        auto from_sh = a.allocate(TierBlockMeta{TierTag::StaticAsset, 777, 0}, 64);
        ASSERT_TRUE(from_sh.accepted());
        EXPECT_TRUE(from_sh.from_shield);
        EXPECT_EQ(from_sh.chunk_index, UINT32_MAX);

        auto fail = a.allocate(TierBlockMeta{TierTag::StaticAsset, 778, 0}, kShieldCap);
        EXPECT_FALSE(fail.accepted());
        EXPECT_TRUE(a.shield_active());
    }

    {
        Arena a;
        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(200 + i), 0},
                384);
            ASSERT_TRUE(r.accepted());
            EXPECT_FALSE(r.from_shield);
        }
        EXPECT_FALSE(a.shield_active());

        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(200 + i), 0},
                640);
            ASSERT_TRUE(r.accepted());
            EXPECT_FALSE(r.from_shield);
            if (cpn_guard::can_cold_to_shield(a.used_bytes(), kTotal)) break;
        }
        EXPECT_TRUE(cpn_guard::can_cold_to_shield(a.used_bytes(), kTotal));
        EXPECT_FALSE(a.shield_active());

        auto r = a.allocate(TierBlockMeta{TierTag::StaticAsset, 299, 0}, 64);
        ASSERT_TRUE(r.accepted());
        EXPECT_TRUE(r.from_shield);
        EXPECT_TRUE(a.shield_active());
    }

    {
        Arena a;
        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(300 + i), 0},
                1);
            ASSERT_TRUE(r.accepted());
            EXPECT_FALSE(r.from_shield);
        }
        EXPECT_FALSE(a.shield_active());
        EXPECT_FALSE(cpn_guard::can_cold_to_shield(a.used_bytes(), kTotal));

        auto s1 = a.allocate(TierBlockMeta{TierTag::StaticAsset, 400, 0}, 1);
        ASSERT_TRUE(s1.accepted());
        EXPECT_TRUE(s1.from_shield);
        EXPECT_TRUE(a.shield_active());
        EXPECT_EQ(s1.chunk_index, UINT32_MAX);

        auto s2 = a.allocate(TierBlockMeta{TierTag::StaticAsset, 401, 0}, 1);
        ASSERT_TRUE(s2.accepted());
        EXPECT_TRUE(s2.from_shield);

        auto s3 = a.allocate(TierBlockMeta{TierTag::StaticAsset, 402, 0}, kShieldCap);
        EXPECT_FALSE(s3.accepted());
        EXPECT_EQ(a.shield().used_bytes(), 65u);
    }

    {
        Arena a;
        auto r = a.allocate(TierBlockMeta{TierTag::StaticAsset, 500, 0}, kChunk + 1);
        EXPECT_EQ(r.accepted(), kShieldCap >= kChunk + 1);
        if (r.accepted()) {
            EXPECT_TRUE(r.from_shield);
        }
    }

    {
        Arena a;
        EXPECT_EQ(a.reclaim_mission(12345), 0u);
        auto r1 = a.allocate(TierBlockMeta{TierTag::StaticAsset, 600, 0}, 1);
        auto r2 = a.allocate(TierBlockMeta{TierTag::StaticAsset, 601, 0}, 1);
        ASSERT_TRUE(r1.accepted());
        ASSERT_TRUE(r2.accepted());
        EXPECT_EQ(a.reclaim_mission(99999), 0u);
        EXPECT_EQ(a.reclaim_mission(600), 1u);
        EXPECT_FALSE(a.shield_active());
    }

    {
        Arena a;
        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(700 + i), 0},
                1);
            ASSERT_TRUE(r.accepted());
        }
        auto force = a.allocate(TierBlockMeta{TierTag::StaticAsset, 799, 0}, 1);
        ASSERT_TRUE(force.accepted());
        ASSERT_TRUE(force.from_shield);
        ASSERT_TRUE(a.shield_active());
        const void* shield_ptr = static_cast<const void*>(&a.shield());

        EXPECT_EQ(a.reclaim_mission(700), 1u);
        EXPECT_TRUE(a.shield_active());
        EXPECT_EQ(static_cast<const void*>(a.active_route_ptr()), shield_ptr);
    }

    {
        Arena a;
        for (std::size_t i = 0; i < kNum; ++i) {
            auto r = a.allocate(
                TierBlockMeta{TierTag::StaticAsset, static_cast<uint32_t>(800 + i), 0},
                kChunk);
            ASSERT_TRUE(r.accepted());
            if (a.shield_active()) break;
        }
        ASSERT_TRUE(a.shield_active());
        ASSERT_TRUE(cpn_guard::can_cold_to_shield(a.used_bytes(), kTotal));
        const void* shield_ptr = static_cast<const void*>(&a.shield());

        EXPECT_EQ(a.reclaim_mission(999999), 0u);
        EXPECT_TRUE(a.shield_active());
        EXPECT_EQ(static_cast<const void*>(a.active_route_ptr()), shield_ptr);
    }
}

template <std::size_t N>
void exerciseFrozenBranches() {
    using Arena = FrozenArena<N>;
    Arena frozen;
    std::array<std::byte, 64> buf{};
    std::memset(buf.data(), 0x22, buf.size());

    EXPECT_FALSE(frozen.is_slot_allocated(static_cast<uint32_t>(N)));
    EXPECT_FALSE(frozen.is_slot_allocated(UINT32_MAX));
    EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(static_cast<uint32_t>(N))));
    EXPECT_FALSE(frozen.unpin(static_cast<uint32_t>(N)));
    EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(0)));
    EXPECT_FALSE(frozen.is_slot_allocated(0));
    EXPECT_FALSE(frozen.unpin(0));

    EXPECT_EQ(frozen.mark_mission_done(1), 0u);

    EXPECT_EQ(frozen.seal_and_publish(std::span<const std::byte>{}, 1,
                                      TierTag::StaticAsset,
                                      FrozenLifetime::PipelineScoped, false),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(buf, 1, TierTag::ComputeIntermediate,
                                      FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(buf, 1, TierTag::HotScratch,
                                      FrozenLifetime::PipelineScoped),
              nullptr);
    EXPECT_EQ(frozen.seal_and_publish(std::span<const std::byte>{}, 1,
                                      TierTag::StaticAsset,
                                      FrozenLifetime::PipelineScoped, true),
              nullptr);
    EXPECT_EQ(frozen.free_slots(), static_cast<uint32_t>(N));

    const FrozenView* pipe = frozen.seal_and_publish(
        buf, 10, TierTag::TelemetryFrame, FrozenLifetime::PipelineScoped);
    ASSERT_NE(pipe, nullptr);
    const uint32_t pslot = pipe->slot_index;
    EXPECT_TRUE(frozen.is_slot_allocated(pslot));
    {
        auto g = frozen.acquire_view(pslot);
        ASSERT_TRUE(static_cast<bool>(g));
        g.release();
    }

    const FrozenView* pin = frozen.seal_and_publish(
        buf, 10, TierTag::TelemetryFrame, FrozenLifetime::ResidentPinned);
    ASSERT_NE(pin, nullptr);
    const uint32_t pinslot = pin->slot_index;

    EXPECT_FALSE(frozen.unpin(pslot));
    EXPECT_EQ(frozen.mark_mission_done(999), 0u);
    EXPECT_EQ(frozen.mark_mission_done(10), 1u);
    EXPECT_FALSE(static_cast<bool>(frozen.acquire_view(pslot)));
    EXPECT_TRUE(frozen.unpin(pinslot));
    EXPECT_EQ(frozen.reclaim_completed(), 2u);
    EXPECT_EQ(frozen.free_slots(), static_cast<uint32_t>(N));

    std::array<const FrozenView*, N> views{};
    for (std::size_t i = 0; i < N; ++i) {
        views[i] = frozen.seal_and_publish(
            buf, 20, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
        ASSERT_NE(views[i], nullptr);
    }
    EXPECT_EQ(frozen.free_slots(), 0u);
    EXPECT_EQ(frozen.seal_and_publish(
                  buf, 20, TierTag::StaticAsset, FrozenLifetime::PipelineScoped),
              nullptr);
}

} // namespace

TEST(TieredMemory, PagedBumpArenaBranchMatrixAllInstantiations) {
    exercisePagedGuardAndBumpBranches<Paged8>();
    exercisePagedGuardAndBumpBranches<Paged10>();
    exercisePagedGuardAndBumpBranches<Paged4>();
    exercisePagedGuardAndBumpBranches<Paged2>();
    exercisePagedHwmAndFallbackBranches<Paged8>();
    exercisePagedHwmAndFallbackBranches<Paged10>();
    exercisePagedHwmAndFallbackBranches<Paged4>();
    exercisePagedHwmAndFallbackBranches<Paged2>();
    SUCCEED();
}

TEST(TieredMemory, FrozenArenaBranchMatrixAllInstantiations) {
    exerciseFrozenBranches<8>();
    exerciseFrozenBranches<4>();
    exerciseFrozenBranches<2>();
    SUCCEED();
}

TEST(TieredMemory, PagedBumpArenaMultiCycleShieldReclaimZeroDrops) {
    using Arena = PagedBumpArena<1024, 2, 50, 64>;
    Arena arena;
    for (uint32_t cycle = 1; cycle <= 5; ++cycle) {
        const TierBlockMeta meta{TierTag::StaticAsset, cycle, 0};
        ASSERT_TRUE(arena.allocate(meta, 1024).accepted());
        ASSERT_TRUE(arena.allocate(meta, 1024).accepted());
        auto spilled = arena.allocate(meta, 512);
        ASSERT_TRUE(spilled.accepted());
        EXPECT_TRUE(spilled.from_shield);
        EXPECT_TRUE(arena.shield_active());

        EXPECT_EQ(arena.reclaim_mission(cycle), 2u);
        EXPECT_EQ(arena.used_bytes(), 0u);
        EXPECT_FALSE(arena.shield_active());
        EXPECT_EQ(arena.shield().used_bytes(), 0u);
    }
    EXPECT_EQ(arena.dropped_count(), 0u);
    EXPECT_EQ(arena.persisted_count(), 15u);
    EXPECT_EQ(arena.persisted_count() + arena.dropped_count(), arena.sent_count());
}

TEST(TieredMemory, FrozenArenaConcurrentAcquireAndReclaimNoUnderflow) {
    FrozenArena<4> frozen;
    std::array<std::byte, 256> payload{};
    payload.fill(std::byte{0x5A});

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> reads{0};
    std::atomic<uint64_t> mismatches{0};

    auto reader_fn = [&]() {
        while (!stop.load(std::memory_order_acquire)) {
            if (auto g = frozen.acquire_view(0)) {
                if (g.view()->data[0] != std::byte{0x5A}) {
                    mismatches.fetch_add(1, std::memory_order_relaxed);
                }
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    std::thread r1(reader_fn);
    std::thread r2(reader_fn);

    for (uint32_t m = 1; m <= 200; ++m) {
        const auto* v = frozen.seal_and_publish(
            payload, m, TierTag::StaticAsset, FrozenLifetime::PipelineScoped);
        if (v) {
            (void)frozen.mark_mission_done(m);
            while (frozen.free_slots() < 4u) {
                (void)frozen.reclaim_completed();
            }
        }
    }

    stop.store(true, std::memory_order_release);
    r1.join();
    r2.join();
    EXPECT_EQ(mismatches.load(std::memory_order_relaxed), 0u);
    EXPECT_EQ(frozen.free_slots(), 4u);
}
