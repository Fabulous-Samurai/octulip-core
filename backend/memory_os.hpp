#pragma once

#include "../include/config.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#if defined(_WIN32)
#include "../core/win_compat.h"
#elif defined(__linux__)
#include <sys/mman.h>
#include <csignal>
#endif

namespace octulip::backend {

class PinnedMemoryArena;

// Global acil durum gostergesi
inline std::atomic<PinnedMemoryArena*> g_emergency_arena{nullptr};

class PinnedMemoryArena {
    private:
    void*    raw_ptr_{nullptr};
    size_t   allocated_bytes_{0};
    bool     is_locked_{false};
    uint32_t last_lock_error_{0};

    void zero_and_evict_fast() noexcept {
        if (!raw_ptr_ || allocated_bytes_ == 0) return;

        #if defined(_WIN32)
        if (is_locked_) {
            ::VirtualUnlock(raw_ptr_, allocated_bytes_);
            is_locked_ = false;
        }
        ::VirtualAlloc(raw_ptr_, allocated_bytes_, MEM_RESET, PAGE_READWRITE);
        ::VirtualFree(raw_ptr_, 0, MEM_RELEASE);
        #else
        if (is_locked_) {
            ::munlock(raw_ptr_, allocated_bytes_);
            is_locked_ = false;
        }
        ::madvise(raw_ptr_, allocated_bytes_, MADV_DONTNEED);
        ::munmap(raw_ptr_, allocated_bytes_);
        #endif
        raw_ptr_ = nullptr;
        allocated_bytes_ = 0;
    }

    public:
    PinnedMemoryArena() = default;

    ~PinnedMemoryArena() noexcept {
        emergency_release();
    }

    PinnedMemoryArena(const PinnedMemoryArena&) = delete;
    PinnedMemoryArena& operator=(const PinnedMemoryArena&) = delete;

    PinnedMemoryArena(PinnedMemoryArena&& other) noexcept
    : raw_ptr_(other.raw_ptr_),
    allocated_bytes_(other.allocated_bytes_),
    is_locked_(other.is_locked_),
    last_lock_error_(other.last_lock_error_) {
        other.raw_ptr_ = nullptr;
        other.allocated_bytes_ = 0;
        other.is_locked_ = false;
        other.last_lock_error_ = 0;
        g_emergency_arena.store(this, std::memory_order_release);
        core::memory_signal_fence();
    }

    PinnedMemoryArena& operator=(PinnedMemoryArena&& other) noexcept {
        if (this != &other) {
            emergency_release();
            raw_ptr_ = other.raw_ptr_;
            allocated_bytes_ = other.allocated_bytes_;
            is_locked_ = other.is_locked_;
            last_lock_error_ = other.last_lock_error_;
            other.raw_ptr_ = nullptr;
            other.allocated_bytes_ = 0;
            other.is_locked_ = false;
            other.last_lock_error_ = 0;
            g_emergency_arena.store(this, std::memory_order_release);
            core::memory_signal_fence();
        }
        return *this;
    }

    void emergency_release() noexcept {
        PinnedMemoryArena* expected = this;
        g_emergency_arena.compare_exchange_strong(
            expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire);
        core::memory_signal_fence();
        zero_and_evict_fast();
    }

    [[nodiscard]] bool allocate(size_t bytes = core::TOTAL_POOL_BYTES) noexcept {
        emergency_release();

        const size_t aligned_size = (bytes + core::CACHE_LINE_SIZE - 1) & ~(core::CACHE_LINE_SIZE - 1);

        #if defined(_WIN32)
        raw_ptr_ = ::VirtualAlloc(nullptr, aligned_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!raw_ptr_) return false;

        SIZE_T min_ws = 0, max_ws = 0;
        if (::GetProcessWorkingSetSize(::GetCurrentProcess(), &min_ws, &max_ws)) {
            const SIZE_T needed  = aligned_size + (4ULL * 1024ULL * 1024ULL);
            const SIZE_T new_min = (min_ws < needed) ? needed : min_ws;
            const SIZE_T new_max = (max_ws < new_min * 2) ? (new_min * 2) : max_ws;
            ::SetProcessWorkingSetSize(::GetCurrentProcess(), new_min, new_max);
        }

        is_locked_ = (::VirtualLock(raw_ptr_, aligned_size) != 0);
        last_lock_error_ = is_locked_ ? 0u : static_cast<uint32_t>(::GetLastError());
        #else
        raw_ptr_ = ::mmap(nullptr, aligned_size,
                          PROT_READ | PROT_WRITE,
                          MAP_ANONYMOUS | MAP_SHARED
                          #if defined(MAP_POPULATE)
                          | MAP_POPULATE
                          #endif
                          , -1, 0);

        if (raw_ptr_ == MAP_FAILED) {
            raw_ptr_ = nullptr;
            return false;
        }
        is_locked_ = (::mlock(raw_ptr_, aligned_size) == 0);
        last_lock_error_ = 0;
        #endif
        allocated_bytes_ = aligned_size;
        std::memset(raw_ptr_, 0, allocated_bytes_);

        core::memory_signal_fence();
        g_emergency_arena.store(this, std::memory_order_release);
        return true;
    }

    [[nodiscard]] uint8_t* data() noexcept { return static_cast<uint8_t*>(raw_ptr_); }
    [[nodiscard]] const uint8_t* data() const noexcept { return static_cast<const uint8_t*>(raw_ptr_); }
    [[nodiscard]] size_t size() const noexcept { return allocated_bytes_; }
    [[nodiscard]] bool is_valid() const noexcept { return raw_ptr_ != nullptr; }
    [[nodiscard]] bool is_locked() const noexcept { return is_locked_; }
    [[nodiscard]] uint32_t last_lock_error() const noexcept { return last_lock_error_; }
};

inline std::atomic_flag g_crash_handler_reentered = ATOMIC_FLAG_INIT;

inline void emergency_release_from_crash() noexcept {
    if (g_crash_handler_reentered.test_and_set(std::memory_order_acquire)) {
        return;
    }
    if (auto* arena = g_emergency_arena.exchange(nullptr, std::memory_order_acq_rel)) {
        arena->emergency_release();
    }
    g_crash_handler_reentered.clear(std::memory_order_release);
}

#if !defined(_WIN32)
inline void posix_crash_handler(int sig) {
    emergency_release_from_crash();
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

inline std::once_flag g_crash_protection_once{};

inline void install_crash_protection() noexcept {
    std::call_once(g_crash_protection_once, []() noexcept {
        #if defined(_WIN32)
        ::AddVectoredExceptionHandler(1, [](PEXCEPTION_POINTERS ep) -> LONG {
            if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
                ep->ExceptionRecord->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION) {
                emergency_release_from_crash();
            }
            return EXCEPTION_CONTINUE_SEARCH;
        });
        #else
        struct sigaction sa{};
        sa.sa_handler = posix_crash_handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND;

        sigaction(SIGSEGV, &sa, nullptr);
        sigaction(SIGABRT, &sa, nullptr);
        sigaction(SIGBUS,  &sa, nullptr);
        sigaction(SIGFPE,  &sa, nullptr);
        #endif
    });
}

} // namespace octulip::backend
