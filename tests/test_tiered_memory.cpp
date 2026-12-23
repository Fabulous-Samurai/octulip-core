#include "include/memory/tiered_memory.hpp"
#include "include/version.hpp"

#include <gtest/gtest.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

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
