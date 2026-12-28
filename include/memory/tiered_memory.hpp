#pragma once

// ============================================================================
// include/memory/tiered_memory.hpp — Octulip v2.2.0
// ColdArena (PagedBumpArena), Pre-Reserved BufferShieldArena (%85 HWM),
// FrozenArena (VirtualProtect/mprotect READ_ONLY + const FrozenView*),
// and CPN Transition Guards.
// ============================================================================

#include <array>
#include "telemetry/octulip_trace.h"
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <thread>
#include <type_traits>

#if defined(_WIN32)
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#else
  #include <sys/mman.h>
  #include <unistd.h>
#endif

namespace octulip::memory {

namespace detail {

struct SpinGuard {
    std::atomic_flag& flag;
    explicit SpinGuard(std::atomic_flag& f) noexcept : flag(f) {
        unsigned spins = 0;
        while (flag.test_and_set(std::memory_order_acquire)) {
            if (++spins > 64) {
                spins = 0;
                std::this_thread::yield();
            }
        }
    }
    ~SpinGuard() noexcept { flag.clear(std::memory_order_release); }
    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;
};

} // namespace detail

// ----------------------------------------------------------------------------
// 1. TierTag + Constexpr Policy Table (O(1) lookup, zero heap/branching tree)
// ----------------------------------------------------------------------------
enum class TierTag : uint8_t {
    ComputeIntermediate = 0,
    TelemetryFrame      = 1,
    StaticAsset         = 2,
    HotScratch          = 3,
    Count               = 4
};

struct TierPolicy {
    bool     allows_cold;
    bool     allows_frozen;
    uint64_t cold_threshold_ns;
};

inline constexpr std::array<TierPolicy, static_cast<std::size_t>(TierTag::Count)> kTierPolicies{{
    // ComputeIntermediate: cold allowed for longer intermediate frames
    TierPolicy{true,  false, 500ULL},
    // TelemetryFrame: cold & frozen allowed for burst/flight-recorder frames
    TierPolicy{true,  true,  250ULL},
    // StaticAsset: cold & frozen allowed immediately (threshold 0 ns)
    TierPolicy{true,  true,  0ULL},
    // HotScratch: strictly hot-path, never spills to cold/frozen
    TierPolicy{false, false, UINT64_MAX}
}};

[[nodiscard]] constexpr const TierPolicy& tier_policy(TierTag tag) noexcept {
    const auto idx = static_cast<std::size_t>(tag);
    assert(idx < kTierPolicies.size());
    return kTierPolicies[idx];
}

struct TierBlockMeta {
    TierTag  tag{TierTag::HotScratch};
    uint32_t mission_id{0};
    uint64_t estimated_work_ns{0};
};

// ----------------------------------------------------------------------------
// 2. CPN Transition Guards (exact formal mapping)
// ----------------------------------------------------------------------------
namespace cpn_guard {

inline constexpr std::size_t kShieldHighWatermarkPct = 85;

// Hot -> Cold: type_policy.allows_cold && est_work_ns >= cold_threshold
[[nodiscard]] constexpr bool can_hot_to_cold(TierTag tag, uint64_t est_work_ns) noexcept {
    const TierPolicy& pol = tier_policy(tag);
    return pol.allows_cold && (est_work_ns >= pol.cold_threshold_ns);
}

// Cold -> Shield: cold_occupancy >= 85%
[[nodiscard]] constexpr bool can_cold_to_shield(std::size_t used_bytes,
                                                std::size_t total_bytes) noexcept {
    if (total_bytes == 0) return false;
    return (used_bytes * 100ULL) >= (total_bytes * kShieldHighWatermarkPct);
}

// Cold/Shield -> Frozen: sealed || buffer_full
[[nodiscard]] constexpr bool can_seal_to_frozen(bool sealed, bool buffer_full) noexcept {
    return sealed || buffer_full;
}

// Frozen[Active] -> ReclaimedPool: mission_done && readers == 0
[[nodiscard]] constexpr bool can_reclaim_frozen(bool mission_done, uint32_t readers) noexcept {
    return mission_done && (readers == 0U);
}

} // namespace cpn_guard

// ----------------------------------------------------------------------------
// 3. Frozen Lifetime Modes & Immutable View
// ----------------------------------------------------------------------------
enum class FrozenLifetime : uint8_t {
    PipelineScoped = 0, // lives for pipeline/epoch window; reclaimed on mission_done && readers == 0
    ResidentPinned = 1  // stays pinned across mission_done until explicit unpin()
};

struct alignas(64) FrozenView {
    const std::byte* data{nullptr};
    std::size_t      size_bytes{0};
    std::size_t      capacity_bytes{0};
    uint32_t         slot_index{0};
    uint32_t         mission_id{0};
    uint64_t         epoch{0};
    TierTag          tag{TierTag::StaticAsset};
    FrozenLifetime   lifetime{FrozenLifetime::PipelineScoped};
    bool             read_only_locked{false};

    template <typename T>
    [[nodiscard]] std::span<const T> as_span() const noexcept {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::size_t count = size_bytes / sizeof(T);
        return {reinterpret_cast<const T*>(data), count};
    }
};

// ----------------------------------------------------------------------------
// 4. Pre-Reserved Buffer Shield Arena (%35-%55 of FrozenArena capacity)
//    Activated atomically at >=85% high-watermark; ZERO malloc/mmap/VirtualAlloc.
// ----------------------------------------------------------------------------
template <std::size_t MainCapacityBytes, std::size_t ShieldPercent = 50, std::size_t Align = 64>
    requires (ShieldPercent >= 35 && ShieldPercent <= 55 &&
              std::has_single_bit(Align) && MainCapacityBytes > 0)
class BufferShieldArena {
public:
    static constexpr std::size_t kRawShieldBytes = (MainCapacityBytes * ShieldPercent) / 100ULL;
    static constexpr std::size_t kCapacityBytes  =
        (kRawShieldBytes + Align - 1ULL) & ~(Align - 1ULL);

private:
    alignas(Align) std::array<std::byte, kCapacityBytes> storage_{};
    std::atomic<std::size_t> cursor_{0};
    std::atomic<bool>        active_{false};

public:
    BufferShieldArena() noexcept = default;

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return kCapacityBytes; }
    [[nodiscard]] static constexpr std::size_t shield_percent() noexcept { return ShieldPercent; }

    [[nodiscard]] bool is_active() const noexcept {
        return active_.load(std::memory_order_acquire);
    }

    void activate() noexcept {
        active_.store(true, std::memory_order_release);
    }

    [[nodiscard]] std::size_t used_bytes() const noexcept {
        return cursor_.load(std::memory_order_acquire);
    }

    // Lock-free atomic bump allocation (no syscall, no heap alloc).
    [[nodiscard]] std::byte* try_alloc(std::size_t bytes, std::size_t align = Align) noexcept {
        if (bytes == 0 || !std::has_single_bit(align) || align > Align) return nullptr;
        std::size_t cur = cursor_.load(std::memory_order_relaxed);
        for (;;) {
            const std::size_t aligned = (cur + align - 1ULL) & ~(align - 1ULL);
            if (aligned > kCapacityBytes || bytes > (kCapacityBytes - aligned)) {
                return nullptr;
            }
            const std::size_t next = aligned + bytes;
            if (cursor_.compare_exchange_weak(cur, next,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
                return storage_.data() + aligned;
            }
        }
    }

    void reset() noexcept {
        cursor_.store(0, std::memory_order_release);
        active_.store(false, std::memory_order_release);
    }
};

// ----------------------------------------------------------------------------
// 5. ColdArena (PagedBumpArena)
//    Groups allocations by mission_id into fixed-capacity chunks for O(1) bulk reclaim.
//    Routes overflow atomically to pre-reserved BufferShieldArena at >=85% HWM.
//    Guarantees exact loss accounting: persisted + dropped == sent.
// ----------------------------------------------------------------------------
template <std::size_t ChunkBytes = 4096, std::size_t NumChunks = 16,
          std::size_t ShieldPercent = 50, std::size_t Align = 64>
    requires (std::has_single_bit(Align) && ChunkBytes >= Align &&
              NumChunks > 0 && ShieldPercent >= 35 && ShieldPercent <= 55)
class PagedBumpArena {
public:
    static constexpr std::size_t kChunkBytes    = ChunkBytes;
    static constexpr std::size_t kNumChunks     = NumChunks;
    static constexpr std::size_t kTotalCapacity = ChunkBytes * NumChunks;
    static constexpr std::size_t kChunkAlignBase = std::bit_ceil(ChunkBytes);
    static constexpr std::size_t kChunkAlignment =
        (kChunkAlignBase > (~std::size_t{0} >> 1)) ? kChunkAlignBase : (kChunkAlignBase << 1);

    using ShieldType = BufferShieldArena<kTotalCapacity, ShieldPercent, Align>;

    struct alignas(kChunkAlignment) Chunk {
        std::array<std::byte, ChunkBytes> storage{};
        std::size_t offset{0};
        uint32_t    mission_id{0};
        bool        in_use{false};
        bool        sealed{false};
    };

    struct AllocResult {
        std::byte* ptr{nullptr};
        uint32_t   chunk_index{UINT32_MAX};
        bool       from_shield{false};
        bool       accepted() const noexcept { return ptr != nullptr; }
    };

private:
    static constexpr std::size_t kMaxShieldMissions = 256;

    std::array<Chunk, NumChunks>             chunks_{};
    std::size_t                              total_used_{0};
    ShieldType                               shield_{};
    std::array<uint32_t, kMaxShieldMissions> shield_missions_{};
    std::array<bool, kMaxShieldMissions>     shield_mission_live_{};
    std::size_t                              shield_live_count_{0};
    bool                                     shield_overflow_untracked_{false};
    mutable std::atomic_flag                 lock_ = ATOMIC_FLAG_INIT;
    std::atomic<void*>                       active_route_{nullptr};
    std::atomic<uint64_t>                    sent_{0};
    std::atomic<uint64_t>                    persisted_{0};
    std::atomic<uint64_t>                    dropped_{0};

    void record_shield_mission(uint32_t mission_id) noexcept {
        std::size_t free_idx = kMaxShieldMissions;
        for (std::size_t i = 0; i < kMaxShieldMissions; ++i) {
            if (shield_mission_live_[i]) {
                if (shield_missions_[i] == mission_id) return;
            } else if (free_idx == kMaxShieldMissions) {
                free_idx = i;
            }
        }
        if (free_idx < kMaxShieldMissions) {
            shield_missions_[free_idx] = mission_id;
            shield_mission_live_[free_idx] = true;
            ++shield_live_count_;
        } else {
            shield_overflow_untracked_ = true;
        }
    }

    [[nodiscard]] std::byte* bump_in_chunk(Chunk& c, std::size_t bytes, std::size_t align) noexcept {
        if (bytes == 0 || !std::has_single_bit(align) || align > kChunkAlignment) return nullptr;
        if (c.offset > ChunkBytes) return nullptr;
        if (align - 1ULL > (~std::size_t{0}) - c.offset) return nullptr;
        const std::size_t aligned = (c.offset + align - 1ULL) & ~(align - 1ULL);
        if (aligned > ChunkBytes || bytes > (ChunkBytes - aligned)) return nullptr;
        std::byte* p = c.storage.data() + aligned;
        if ((reinterpret_cast<std::uintptr_t>(p) & (align - 1ULL)) != 0) return nullptr;
        total_used_ += (aligned + bytes) - c.offset;
        c.offset = aligned + bytes;
        return p;
    }

public:
    PagedBumpArena() noexcept {
        active_route_.store(chunks_.data(), std::memory_order_release);
    }

    [[nodiscard]] static constexpr std::size_t total_capacity() noexcept { return kTotalCapacity; }
    [[nodiscard]] std::size_t used_bytes() const noexcept {
        detail::SpinGuard guard(lock_);
        return total_used_;
    }
    [[nodiscard]] bool shield_active() const noexcept { return shield_.is_active(); }
    [[nodiscard]] const ShieldType& shield() const noexcept { return shield_; }
    [[nodiscard]] void* active_route_ptr() const noexcept {
        return active_route_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint64_t sent_count() const noexcept { return sent_.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t persisted_count() const noexcept { return persisted_.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t dropped_count() const noexcept { return dropped_.load(std::memory_order_acquire); }

    [[nodiscard]] AllocResult allocate(const TierBlockMeta& meta,
                                       std::size_t bytes,
                                       std::size_t align = Align) noexcept {
        OCTULIP_ZONE("BufferShield::RotateOrGuard");
        sent_.fetch_add(1, std::memory_order_relaxed);
        detail::SpinGuard guard(lock_);

        // Guard: Hot -> Cold
        if (!cpn_guard::can_hot_to_cold(meta.tag, meta.estimated_work_ns) ||
            bytes == 0 || !std::has_single_bit(align)) {
            dropped_.fetch_add(1, std::memory_order_release);
            return {};
        }

        // Guard: Cold -> Shield (%85 high-watermark, atomic pointer redirection only)
        if (cpn_guard::can_cold_to_shield(total_used_, kTotalCapacity)) {
            if (!shield_.is_active()) {
                shield_.activate();
                active_route_.store(&shield_, std::memory_order_release);
                OCTULIP_MESSAGE("BufferShield HWM >= 85% activated");
            }
            std::byte* sp = shield_.try_alloc(bytes, align);
            if (sp != nullptr) {
                record_shield_mission(meta.mission_id);
                persisted_.fetch_add(1, std::memory_order_release);
                return {sp, UINT32_MAX, true};
            }
            dropped_.fetch_add(1, std::memory_order_release);
            return {};
        }

        // Prefer existing unsealed chunk belonging to the same mission_id
        for (std::size_t i = 0; i < NumChunks; ++i) {
            Chunk& c = chunks_[i];
            if (c.in_use && !c.sealed && c.mission_id == meta.mission_id) {
                if (std::byte* p = bump_in_chunk(c, bytes, align)) {
                    persisted_.fetch_add(1, std::memory_order_release);
                    return {p, static_cast<uint32_t>(i), false};
                }
            }
        }

        // Otherwise claim a fresh chunk for this mission_id
        for (std::size_t i = 0; i < NumChunks; ++i) {
            Chunk& c = chunks_[i];
            if (!c.in_use) {
                c.in_use = true;
                c.sealed = false;
                c.mission_id = meta.mission_id;
                c.offset = 0;
                if (std::byte* p = bump_in_chunk(c, bytes, align)) {
                    if (cpn_guard::can_cold_to_shield(total_used_, kTotalCapacity)) {
                        shield_.activate();
                        active_route_.store(&shield_, std::memory_order_release);
                        OCTULIP_MESSAGE("BufferShield HWM >= 85% activated");
                    }
                    persisted_.fetch_add(1, std::memory_order_release);
                    return {p, static_cast<uint32_t>(i), false};
                }
                c.in_use = false;
                break;
            }
        }

        // Main arena full -> spill into pre-reserved Shield
        if (!shield_.is_active()) {
            shield_.activate();
            active_route_.store(&shield_, std::memory_order_release);
            OCTULIP_MESSAGE("BufferShield full fallback activated");
        }
        if (std::byte* sp = shield_.try_alloc(bytes, align)) {
            record_shield_mission(meta.mission_id);
            persisted_.fetch_add(1, std::memory_order_release);
            return {sp, UINT32_MAX, true};
        }

        // Both main and shield exhausted -> deterministic drop accounting
        dropped_.fetch_add(1, std::memory_order_release);
        return {};
    }

    // O(1) per-chunk bulk reclamation for a completed mission_id
    std::size_t reclaim_mission(uint32_t mission_id) noexcept {
        detail::SpinGuard guard(lock_);
        std::size_t reclaimed_chunks = 0;
        for (auto& c : chunks_) {
            if (c.in_use && c.mission_id == mission_id) {
                total_used_ -= c.offset;
                c.offset = 0;
                c.mission_id = 0;
                c.sealed = false;
                c.in_use = false;
                ++reclaimed_chunks;
            }
        }
        for (std::size_t i = 0; i < kMaxShieldMissions; ++i) {
            if (shield_mission_live_[i] && shield_missions_[i] == mission_id) {
                shield_mission_live_[i] = false;
                shield_missions_[i] = 0;
                --shield_live_count_;
            }
        }
        if (!shield_overflow_untracked_ &&
            shield_live_count_ == 0 &&
            !cpn_guard::can_cold_to_shield(total_used_, kTotalCapacity)) {
            shield_.reset();
            active_route_.store(chunks_.data(), std::memory_order_release);
        }
        return reclaimed_chunks;
    }

    void reset_all() noexcept {
        detail::SpinGuard guard(lock_);
        for (auto& c : chunks_) {
            c.offset = 0;
            c.mission_id = 0;
            c.sealed = false;
            c.in_use = false;
        }
        total_used_ = 0;
        shield_mission_live_.fill(false);
        shield_missions_.fill(0);
        shield_live_count_ = 0;
        shield_overflow_untracked_ = false;
        shield_.reset();
        active_route_.store(chunks_.data(), std::memory_order_release);
    }
};

using ColdArena = PagedBumpArena<>;

// ----------------------------------------------------------------------------
// 6. OS Page Helpers for FrozenArena (VirtualProtect / mprotect READ_ONLY)
// ----------------------------------------------------------------------------
namespace os_page {

inline std::size_t page_size() noexcept {
#if defined(_WIN32)
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    return si.dwPageSize > 0 ? static_cast<std::size_t>(si.dwPageSize) : 4096ULL;
#else
    long sz = sysconf(_SC_PAGESIZE);
    return sz > 0 ? static_cast<std::size_t>(sz) : 4096ULL;
#endif
}

inline std::size_t align_to_page(std::size_t bytes) noexcept {
    const std::size_t ps = page_size();
    return (bytes + ps - 1ULL) & ~(ps - 1ULL);
}

inline void* alloc_rw(std::size_t aligned_bytes) noexcept {
#if defined(_WIN32)
    return VirtualAlloc(nullptr, aligned_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* p = mmap(nullptr, aligned_bytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? nullptr : p;
#endif
}

inline bool set_read_only(void* ptr, std::size_t aligned_bytes) noexcept {
    if (!ptr || aligned_bytes == 0) return false;
#if defined(_WIN32)
    DWORD old_prot = 0;
    return VirtualProtect(ptr, aligned_bytes, PAGE_READONLY, &old_prot) != 0;
#else
    return mprotect(ptr, aligned_bytes, PROT_READ) == 0;
#endif
}

inline void free_pages(void* ptr, std::size_t aligned_bytes) noexcept {
    if (!ptr) return;
#if defined(_WIN32)
    (void)aligned_bytes;
    VirtualFree(ptr, 0, MEM_RELEASE);
#else
    munmap(ptr, aligned_bytes);
#endif
}

} // namespace os_page

// ----------------------------------------------------------------------------
// 7. FrozenArena (Write-Once, READ_ONLY Pages + Immutable const FrozenView*)
//    No single-object delete. Bulk O(1) reclaim on mission_done && readers == 0.
// ----------------------------------------------------------------------------
template <std::size_t MaxSlots = 16>
class FrozenArena {
public:
    static constexpr std::size_t kMaxSlots = MaxSlots;
    static constexpr uint32_t    kReclaimingBit = 0x80000000u;

    struct Slot {
        void*                           page_ptr{nullptr};
        std::size_t                     page_bytes{0};
        FrozenView                      view_meta{};
        std::atomic<const FrozenView*>  published{nullptr};
        std::atomic<uint32_t>           readers{0};
        std::atomic<bool>               mission_done{false};
        bool                            allocated{false};
    };

    class ReadGuard {
        Slot*             slot_{nullptr};
        const FrozenView* view_{nullptr};
    public:
        ReadGuard() noexcept = default;
        ReadGuard(Slot* s, const FrozenView* v) noexcept : slot_(s), view_(v) {}
        ReadGuard(const ReadGuard&) = delete;
        ReadGuard& operator=(const ReadGuard&) = delete;
        ReadGuard(ReadGuard&& o) noexcept : slot_(o.slot_), view_(o.view_) {
            o.slot_ = nullptr;
            o.view_ = nullptr;
        }
        ReadGuard& operator=(ReadGuard&& o) noexcept {
            if (this != &o) {
                release();
                slot_ = o.slot_;
                view_ = o.view_;
                o.slot_ = nullptr;
                o.view_ = nullptr;
            }
            return *this;
        }
        ~ReadGuard() noexcept { release(); }

        void release() noexcept {
            if (slot_) {
                slot_->readers.fetch_sub(1, std::memory_order_release);
                slot_ = nullptr;
                view_ = nullptr;
            }
        }

        [[nodiscard]] const FrozenView* view() const noexcept { return view_; }
        [[nodiscard]] explicit operator bool() const noexcept { return view_ != nullptr; }
    };

private:
    std::array<Slot, MaxSlots> slots_{};
    std::array<uint32_t, MaxSlots> free_stack_{};
    uint32_t free_top_{0};
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    std::atomic<uint64_t> active_mask_{0}; // O(1) visibility bitmask (up to 64 slots)
    uint64_t epoch_seq_{1};

    static_assert(MaxSlots <= 64, "active_mask_ supports up to 64 slots");

    void release_slot_pages(Slot& s) noexcept {
        if (s.page_ptr) {
            os_page::free_pages(s.page_ptr, s.page_bytes);
            s.page_ptr = nullptr;
            s.page_bytes = 0;
        }
        s.published.store(nullptr, std::memory_order_release);
        s.mission_done.store(false, std::memory_order_release);
        s.view_meta = {};
        s.allocated = false;
    }

public:
    FrozenArena() noexcept {
        for (uint32_t i = 0; i < MaxSlots; ++i) {
            slots_[i].readers.store(kReclaimingBit, std::memory_order_relaxed);
            free_stack_[i] = static_cast<uint32_t>(MaxSlots - 1U - i);
        }
        free_top_ = static_cast<uint32_t>(MaxSlots);
    }

    ~FrozenArena() noexcept {
        for (auto& s : slots_) {
            release_slot_pages(s);
        }
    }

    FrozenArena(const FrozenArena&) = delete;
    FrozenArena& operator=(const FrozenArena&) = delete;

    // Seal cold bytes into a READ_ONLY page and atomically publish const FrozenView*.
    [[nodiscard]] const FrozenView* seal_and_publish(std::span<const std::byte> src,
                                                     uint32_t mission_id,
                                                     TierTag tag,
                                                     FrozenLifetime lifetime,
                                                     bool buffer_full = false) noexcept {
        if (!cpn_guard::can_seal_to_frozen(!src.empty(), buffer_full)) return nullptr;
        detail::SpinGuard guard(lock_);
        if (!tier_policy(tag).allows_frozen || free_top_ == 0) return nullptr;

        const uint32_t idx = free_stack_[--free_top_];
        Slot& s = slots_[idx];
        const std::size_t aligned_bytes = os_page::align_to_page(src.size());
        void* page = os_page::alloc_rw(aligned_bytes);
        if (!page) {
            free_stack_[free_top_++] = idx;
            return nullptr;
        }

        std::memcpy(page, src.data(), src.size());
        const bool locked = os_page::set_read_only(page, aligned_bytes);
        if (!locked) {
            os_page::free_pages(page, aligned_bytes);
            free_stack_[free_top_++] = idx;
            return nullptr;
        }

        s.page_ptr   = page;
        s.page_bytes = aligned_bytes;
        s.allocated  = true;
        s.mission_done.store(false, std::memory_order_relaxed);

        s.view_meta = FrozenView{
            .data             = static_cast<const std::byte*>(page),
            .size_bytes       = src.size(),
            .capacity_bytes   = aligned_bytes,
            .slot_index       = idx,
            .mission_id       = mission_id,
            .epoch            = epoch_seq_++,
            .tag              = tag,
            .lifetime         = lifetime,
            .read_only_locked = true
        };

        // Clear kReclaimingBit AFTER view_meta is complete and BEFORE publish.
        s.readers.store(0, std::memory_order_release);
        // Single atomic immutable publish (release)
        s.published.store(&s.view_meta, std::memory_order_release);
        active_mask_.fetch_or(1ULL << idx, std::memory_order_release);
        return &s.view_meta;
    }

    // Hot-path safe immutable read acquisition (CAS prevents entering during reclaim).
    [[nodiscard]] ReadGuard acquire_view(uint32_t slot_index) noexcept {
        if (slot_index >= MaxSlots) return {};
        Slot& s = slots_[slot_index];
        uint32_t r = s.readers.load(std::memory_order_acquire);
        for (;;) {
            if ((r & kReclaimingBit) != 0) return {};
            if (s.readers.compare_exchange_weak(r, r + 1u,
                                                std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
                break;
            }
        }
        const FrozenView* v = s.published.load(std::memory_order_acquire);
        if (!v || s.mission_done.load(std::memory_order_acquire)) {
            s.readers.fetch_sub(1u, std::memory_order_release);
            return {};
        }
        return ReadGuard{&s, v};
    }

    // Control-path O(1) mission::done:
    //   - PipelineScoped slots become invisible immediately (atomic nullptr + mask clear).
    //   - ResidentPinned slots stay pinned & visible until explicit unpin().
    std::size_t mark_mission_done(uint32_t mission_id) noexcept {
        detail::SpinGuard guard(lock_);
        std::size_t marked = 0;
        for (uint32_t i = 0; i < MaxSlots; ++i) {
            Slot& s = slots_[i];
            if (!s.allocated || s.view_meta.mission_id != mission_id) continue;
            if (s.view_meta.lifetime == FrozenLifetime::ResidentPinned) continue;
            s.mission_done.store(true, std::memory_order_release);
            s.published.store(nullptr, std::memory_order_release);
            active_mask_.fetch_and(~(1ULL << i), std::memory_order_release);
            ++marked;
        }
        return marked;
    }

    // Explicit unpin for ResidentPinned slots (marks eligible for cold reclaim).
    bool unpin(uint32_t slot_index) noexcept {
        if (slot_index >= MaxSlots) return false;
        detail::SpinGuard guard(lock_);
        Slot& s = slots_[slot_index];
        if (!s.allocated || s.view_meta.lifetime != FrozenLifetime::ResidentPinned) return false;
        s.mission_done.store(true, std::memory_order_release);
        s.published.store(nullptr, std::memory_order_release);
        active_mask_.fetch_and(~(1ULL << slot_index), std::memory_order_release);
        return true;
    }

    // Cold-core O(1) bulk chunk reclaim for slots where (mission_done && readers == 0).
    std::size_t reclaim_completed() noexcept {
        detail::SpinGuard guard(lock_);
        std::size_t reclaimed = 0;
        for (uint32_t i = 0; i < MaxSlots; ++i) {
            Slot& s = slots_[i];
            if (!s.allocated || !s.mission_done.load(std::memory_order_acquire)) continue;
            uint32_t expected = 0;
            if (!s.readers.compare_exchange_strong(expected, kReclaimingBit,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
                continue;
            }
            release_slot_pages(s);
            free_stack_[free_top_++] = i;
            ++reclaimed;
        }
        return reclaimed;
    }

    [[nodiscard]] bool is_slot_allocated(uint32_t idx) const noexcept {
        if (idx >= MaxSlots) return false;
        detail::SpinGuard guard(lock_);
        return slots_[idx].allocated;
    }

    [[nodiscard]] uint64_t active_mask() const noexcept {
        return active_mask_.load(std::memory_order_acquire);
    }

    [[nodiscard]] uint32_t free_slots() const noexcept {
        detail::SpinGuard guard(lock_);
        return free_top_;
    }
};

// RAII EpochGuard for PipelineScoped mission lifetime
template <std::size_t MaxSlots = 16>
class FrozenEpochGuard {
    FrozenArena<MaxSlots>& arena_;
    uint32_t               mission_id_;
public:
    FrozenEpochGuard(FrozenArena<MaxSlots>& arena, uint32_t mission_id) noexcept
        : arena_(arena), mission_id_(mission_id) {}
    FrozenEpochGuard(const FrozenEpochGuard&) = delete;
    FrozenEpochGuard& operator=(const FrozenEpochGuard&) = delete;
    ~FrozenEpochGuard() noexcept {
        (void)arena_.mark_mission_done(mission_id_);
        (void)arena_.reclaim_completed();
    }
};

} // namespace octulip::memory
