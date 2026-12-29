#pragma once

// ============================================================================
// include/ipc/shm_seqlock_channel.hpp — Cross-Process 1W-NR Seqlock Channel
//
// Places octulip::telemetry::Seqlock<T> directly inside a ShmArena payload.
// Subscribers attach with OS-enforced read-only memory protection (PROT_READ /
// FILE_MAP_READ) so consumers can never corrupt producer state.
// Zero raw pointers inside shared memory — 100% ASLR-safe across processes.
// ============================================================================

#include "shm_arena.hpp"
#include "../telemetry/seqlock.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string_view>
#include <type_traits>

namespace octulip::ipc {

template <typename T>
    requires std::is_trivially_copyable_v<T>
class ShmSeqlockChannel {
public:
    using LockType = octulip::telemetry::Seqlock<T>;

    static constexpr uint64_t kLayoutHash =
        fnv1a64_mix(
            fnv1a64_mix(
                fnv1a64_mix(fnv1a64_str("OCTULIP_SHM_SEQLOCK_V1"), sizeof(T)),
                alignof(T)),
            sizeof(LockType));

    ShmSeqlockChannel() noexcept = default;
    ~ShmSeqlockChannel() noexcept = default;

    ShmSeqlockChannel(const ShmSeqlockChannel&) = delete;
    ShmSeqlockChannel& operator=(const ShmSeqlockChannel&) = delete;
    ShmSeqlockChannel(ShmSeqlockChannel&&) noexcept = default;
    ShmSeqlockChannel& operator=(ShmSeqlockChannel&&) noexcept = default;

    [[nodiscard]] bool create(std::string_view name, bool unlink_on_close = true) noexcept {
        if (!arena_.open(name, sizeof(LockType), kLayoutHash, ShmMode::OwnerCreate, unlink_on_close)) {
            return false;
        }
        new (arena_.payload_data()) LockType();
        arena_.mark_ready();
        return true;
    }

    [[nodiscard]] bool attach_readonly(std::string_view name) noexcept {
        return arena_.open(name, sizeof(LockType), kLayoutHash, ShmMode::AttachReadOnly, false);
    }

    void publish(const T& value) noexcept {
        assert(arena_.is_open() && !arena_.is_readonly());
        auto* lock = reinterpret_cast<LockType*>(arena_.payload_data());
        if (lock) {
            lock->publish(value);
        }
    }

    [[nodiscard]] bool try_read(T& out) const noexcept {
        const std::byte* p = arena_.payload_data_const();
        if (!p) return false;
        return reinterpret_cast<const LockType*>(p)->try_read(out);
    }

    [[nodiscard]] bool try_read_bounded(T& out, uint32_t max_spins) const noexcept {
        const std::byte* p = arena_.payload_data_const();
        if (!p) return false;
        const auto* lock = reinterpret_cast<const LockType*>(p);
        for (uint32_t i = 0; i < max_spins; ++i) {
            if (lock->try_read(out)) {
                return true;
            }
#if defined(__x86_64__) || defined(_M_X64)
            _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER)
            __yield();
#else
            __asm__ volatile("yield" ::: "memory");
#endif
#endif
        }
        return false;
    }

    [[nodiscard]] T read() const noexcept {
        const std::byte* p = arena_.payload_data_const();
        if (!p) return T{};
        return reinterpret_cast<const LockType*>(p)->read();
    }

    [[nodiscard]] uint64_t sequence() const noexcept {
        const std::byte* p = arena_.payload_data_const();
        return p ? reinterpret_cast<const LockType*>(p)->sequence() : 0ULL;
    }

    void close() noexcept { arena_.close(); }
    [[nodiscard]] bool is_open() const noexcept { return arena_.is_open(); }
    [[nodiscard]] ShmArena& arena() noexcept { return arena_; }
    [[nodiscard]] const ShmArena& arena() const noexcept { return arena_; }

private:
    ShmArena arena_{};
};

} // namespace octulip::ipc
