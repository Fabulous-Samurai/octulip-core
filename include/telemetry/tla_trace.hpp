#pragma once

// ============================================================================
// include/telemetry/tla_trace.hpp — Compile-Time Opt-In TLA+ NDJSON Trace Sink
//
// Controlled by OCTULIP_ENABLE_TLA_TRACE (default: 0).
// ODR rule: every translation unit linked into a binary MUST compile with the
// identical OCTULIP_ENABLE_TLA_TRACE value (0 or 1).
//
// When OCTULIP_ENABLE_TLA_TRACE == 0:
//   - Zero extra struct fields, zero mutexes, zero atomic operations, and zero
//     binary/runtime overhead across ChaseLevDeque and OctahedralMemorySupervisor.
// When OCTULIP_ENABLE_TLA_TRACE == 1:
//   - TlaTraceRecorder::mutex() serializes each logical TLA+ action together with
//     its deterministic LF-terminated NDJSON record emission so traces represent
//     a strict, race-free linearization order under ASan+UBSan and TSan.
// ============================================================================

#ifndef OCTULIP_ENABLE_TLA_TRACE
#define OCTULIP_ENABLE_TLA_TRACE 0
#endif

#include <cstdint>

#if OCTULIP_ENABLE_TLA_TRACE

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string_view>

namespace octulip::telemetry {

namespace detail {
inline thread_local std::uint32_t tl_tla_trace_actor_id{1u};
} // namespace detail

/// Assigns the thread-local thief actor identifier (1 -> "thief1", 2 -> "thief2", ...).
inline void set_tla_trace_actor_id(std::uint32_t id) noexcept {
    detail::tl_tla_trace_actor_id = id;
}

/// Returns the thread-local thief actor identifier for trace emission.
[[nodiscard]] inline std::uint32_t get_tla_trace_actor_id() noexcept {
    return detail::tl_tla_trace_actor_id;
}

/// Singleton deterministic NDJSON session recorder for TLA+ runtime trace validation.
class TlaTraceRecorder {
public:
    static TlaTraceRecorder& instance() noexcept {
        static TlaTraceRecorder recorder{};
        return recorder;
    }

    TlaTraceRecorder(const TlaTraceRecorder&) = delete;
    TlaTraceRecorder& operator=(const TlaTraceRecorder&) = delete;

    [[nodiscard]] std::mutex& mutex() noexcept { return trace_mu_; }

    [[nodiscard]] bool start(const char* path) noexcept {
        if (!path || path[0] == '\0') {
            return false;
        }
        std::lock_guard<std::mutex> lock{trace_mu_};
        if (file_ != nullptr) {
            (void)std::fflush(file_);
            (void)std::fclose(file_);
            file_ = nullptr;
            active_.store(false, std::memory_order_release);
        }
        file_ = std::fopen(path, "wb");
        const bool ok{file_ != nullptr};
        active_.store(ok, std::memory_order_release);
        return ok;
    }

    void stop() noexcept {
        std::lock_guard<std::mutex> lock{trace_mu_};
        active_.store(false, std::memory_order_release);
        if (file_ != nullptr) {
            (void)std::fflush(file_);
            (void)std::fclose(file_);
            file_ = nullptr;
        }
    }

    [[nodiscard]] bool is_active() const noexcept {
        return active_.load(std::memory_order_acquire);
    }

    /// Emits a ChaseLevDeque trace line. Caller MUST hold `mutex()`.
    void emit_chase_lev_locked(std::string_view event,
                               bool is_owner,
                               std::uint32_t thief_id,
                               std::uint64_t task_id,
                               std::int64_t b,
                               std::int64_t t,
                               bool won,
                               std::int64_t top,
                               std::int64_t bottom) noexcept {
        if (!file_ || !active_.load(std::memory_order_relaxed)) {
            return;
        }
        char actor_buf[32]{};
        if (is_owner) {
            (void)std::snprintf(actor_buf, sizeof(actor_buf), "owner");
        } else {
            (void)std::snprintf(actor_buf, sizeof(actor_buf), "thief%u", thief_id);
        }
        char line[320]{};
        const int n{std::snprintf(
            line,
            sizeof(line),
            "{\"event\":\"%.*s\",\"actor\":\"%s\",\"task\":%llu,"
            "\"b\":%lld,\"t\":%lld,\"won\":%s,\"top\":%lld,\"bottom\":%lld}\n",
            static_cast<int>(event.size()),
            event.data(),
            actor_buf,
            static_cast<unsigned long long>(task_id),
            static_cast<long long>(b),
            static_cast<long long>(t),
            won ? "true" : "false",
            static_cast<long long>(top),
            static_cast<long long>(bottom))};
        if (n > 0 && static_cast<std::size_t>(n) < sizeof(line)) {
            (void)std::fwrite(line, 1u, static_cast<std::size_t>(n), file_);
        }
    }

    /// Emits an OctahedralMemorySupervisor trace line. Caller MUST hold `mutex()`.
    void emit_supervisor_locked(std::string_view event,
                                std::int32_t pool,
                                std::int32_t petal,
                                std::uint32_t edge,
                                std::int32_t swap_pool,
                                std::int32_t swap_petal,
                                std::uint32_t state,
                                std::uint32_t bridge_leases) noexcept {
        if (!file_ || !active_.load(std::memory_order_relaxed)) {
            return;
        }
        char line[320]{};
        const int n{std::snprintf(
            line,
            sizeof(line),
            "{\"event\":\"%.*s\",\"pool\":%d,\"petal\":%d,\"edge\":%u,"
            "\"swap_pool\":%d,\"swap_petal\":%d,\"state\":%u,\"bridge_leases\":%u}\n",
            static_cast<int>(event.size()),
            event.data(),
            pool,
            petal,
            edge,
            swap_pool,
            swap_petal,
            state,
            bridge_leases)};
        if (n > 0 && static_cast<std::size_t>(n) < sizeof(line)) {
            (void)std::fwrite(line, 1u, static_cast<std::size_t>(n), file_);
        }
    }

private:
    TlaTraceRecorder() noexcept = default;
    ~TlaTraceRecorder() { stop(); }

    std::mutex trace_mu_{};
    std::FILE* file_{nullptr};
    std::atomic<bool> active_{false};
};

} // namespace octulip::telemetry

#else // OCTULIP_ENABLE_TLA_TRACE == 0

namespace octulip::telemetry {

/// No-op when OCTULIP_ENABLE_TLA_TRACE == 0.
constexpr void set_tla_trace_actor_id(std::uint32_t) noexcept {
    // Intentional no-op when OCTULIP_ENABLE_TLA_TRACE == 0.
}

/// Returns default thief actor id when OCTULIP_ENABLE_TLA_TRACE == 0.
[[nodiscard]] constexpr std::uint32_t get_tla_trace_actor_id() noexcept {
    return 1u;
}

} // namespace octulip::telemetry

#endif // OCTULIP_ENABLE_TLA_TRACE
