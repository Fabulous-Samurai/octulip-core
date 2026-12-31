#include "../core/chase_lev_deque.h"
#include "../include/telemetry/tla_trace.hpp"
#include "../supervisor/memory_supervisor.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if !OCTULIP_ENABLE_TLA_TRACE
#error "verify/tla_trace_emitter.cpp must be compiled with OCTULIP_ENABLE_TLA_TRACE=1"
#endif

namespace {

void dummy_task_fn(void*, std::uint32_t) noexcept {}

bool emit_chase_lev_trace(const std::filesystem::path& out_path) {
    auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
    const std::string path_str{out_path.string()};
    if (!rec.start(path_str.c_str())) {
        std::fprintf(stderr, "ERROR: Failed to open Chase-Lev trace file: %s\n", path_str.c_str());
        return false;
    }

    constexpr std::size_t kTotalTasks{23};
    std::array<std::atomic<int>, kTotalTasks + 1> seen{};
    for (auto& s : seen) {
        s.store(0, std::memory_order_relaxed);
    }

    auto record_consumed = [&](const octulip::core::OctulipTask& t) -> bool {
        if (t.task_id == 0 || t.task_id > kTotalTasks) {
            std::fprintf(stderr, "ERROR: Invalid task_id %zu\n", t.task_id);
            return false;
        }
        seen[t.task_id].fetch_add(1, std::memory_order_relaxed);
        return true;
    };

    octulip::core::ChaseLevDeque dq{64u};
    octulip::core::OctulipTask tmp{};

    // Phase 1: deterministic owner branches (empty pop, LIFO pop, last-element pop)
    if (dq.pop(tmp)) {
        std::fprintf(stderr, "ERROR: Expected empty pop to fail\n");
        rec.stop();
        return false;
    }
    for (std::size_t id{1}; id <= 3; ++id) {
        if (!dq.push(octulip::core::OctulipTask{&dummy_task_fn, nullptr, id})) {
            rec.stop();
            return false;
        }
    }
    for (int i{0}; i < 3; ++i) {
        if (!dq.pop(tmp) || !record_consumed(tmp)) {
            rec.stop();
            return false;
        }
    }
    if (dq.pop(tmp)) {
        std::fprintf(stderr, "ERROR: Expected second empty pop to fail\n");
        rec.stop();
        return false;
    }

    // Phase 2: concurrent owner + thief1 + thief2 interleaving
    std::atomic<bool> owner_done{false};
    std::atomic<bool> ok{true};

    std::thread thief1{[&]() {
        octulip::telemetry::set_tla_trace_actor_id(1u);
        octulip::core::OctulipTask stolen{};
        while (!owner_done.load(std::memory_order_acquire) || !dq.empty()) {
            if (dq.steal(stolen)) {
                if (!record_consumed(stolen)) {
                    ok.store(false, std::memory_order_release);
                    return;
                }
            } else {
                octulip::core::cpu_relax();
            }
        }
    }};

    std::thread thief2{[&]() {
        octulip::telemetry::set_tla_trace_actor_id(2u);
        octulip::core::OctulipTask stolen{};
        while (!owner_done.load(std::memory_order_acquire) || !dq.empty()) {
            if (dq.steal(stolen)) {
                if (!record_consumed(stolen)) {
                    ok.store(false, std::memory_order_release);
                    return;
                }
            } else {
                octulip::core::cpu_relax();
            }
        }
    }};

    for (std::size_t id{4}; id <= kTotalTasks; ++id) {
        if (!dq.push(octulip::core::OctulipTask{&dummy_task_fn, nullptr, id})) {
            ok.store(false, std::memory_order_release);
            break;
        }
        if ((id % 3u) == 0u) {
            octulip::core::OctulipTask popped{};
            if (dq.pop(popped) && !record_consumed(popped)) {
                ok.store(false, std::memory_order_release);
                break;
            }
        }
    }
    octulip::core::OctulipTask rem{};
    while (dq.pop(rem)) {
        if (!record_consumed(rem)) {
            ok.store(false, std::memory_order_release);
            break;
        }
    }
    owner_done.store(true, std::memory_order_release);

    thief1.join();
    thief2.join();
    rec.stop();

    if (!ok.load(std::memory_order_acquire)) {
        return false;
    }
    for (std::size_t id{1}; id <= kTotalTasks; ++id) {
        const int count{seen[id].load(std::memory_order_relaxed)};
        if (count != 1) {
            std::fprintf(stderr, "ERROR: Task %zu observed %d times (expected 1)\n", id, count);
            return false;
        }
    }
    return true;
}

bool run_feed_grain_harvest_cycle(octulip::supervisor::OctahedralMemorySupervisor& sup,
                                  std::uint8_t pool_id,
                                  bool use_bank_overloads) {
    auto* f = sup.grant_feed_slot(pool_id);
    if (!f) return false;
    if (use_bank_overloads) {
        if (!sup.commit_feed(pool_id, f, 128u)) return false;
    } else {
        sup.commit_feed(pool_id, 128u);
    }

    auto* g = sup.grant_grain_slot(pool_id);
    if (!g) return false;
    if (use_bank_overloads) {
        if (!sup.commit_grain(pool_id, g)) return false;
    } else {
        sup.commit_grain(pool_id);
    }

    auto* h = sup.grant_harvest_slot(pool_id);
    if (!h) return false;
    if (use_bank_overloads) {
        return sup.release_harvest_slot(pool_id, h);
    }
    return sup.release_harvest_slot(pool_id);
}

bool emit_supervisor_trace(const std::filesystem::path& out_path) {
    auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
    const std::string path_str{out_path.string()};
    if (!rec.start(path_str.c_str())) {
        std::fprintf(stderr, "ERROR: Failed to open Supervisor trace file: %s\n", path_str.c_str());
        return false;
    }

    octulip::supervisor::OctahedralMemorySupervisor sup{};
    if (!sup.initialize(3u)) {
        rec.stop();
        return false;
    }

    // 1. Standard Feed -> Grain -> Harvest + neighbor swap (pool 0)
    if (!run_feed_grain_harvest_cycle(sup, 0u, true)) {
        rec.stop();
        return false;
    }

    // 2. BridgeAcquireMiss on empty pool 1
    if (sup.bridge_harvest_acquire_locked(1u, 0u) != nullptr) {
        rec.stop();
        return false;
    }

    // 3. BridgeAcquireHit + blocked release_harvest_slot + BridgeRelease + unblock on pool 2
    auto* f0 = sup.grant_feed_slot(2u);
    if (!f0 || !sup.commit_feed(2u, f0, 64u)) {
        rec.stop();
        return false;
    }
    auto* g0 = sup.grant_grain_slot(2u);
    if (!g0 || !sup.commit_grain(2u, g0)) {
        rec.stop();
        return false;
    }

    auto* f1 = sup.grant_feed_slot(2u);
    if (!f1) {
        rec.stop();
        return false;
    }
    sup.commit_feed(2u, 64u);
    auto* g1 = sup.grant_grain_slot(2u);
    if (!g1) {
        rec.stop();
        return false;
    }
    sup.commit_grain(2u);
    auto* h1 = sup.grant_harvest_slot(2u);
    if (!h1) {
        rec.stop();
        return false;
    }

    auto* leased = sup.bridge_harvest_acquire_locked(2u, 1u);
    if (!leased) {
        rec.stop();
        return false;
    }
    if (sup.release_harvest_slot(2u, h1)) {
        std::fprintf(stderr, "ERROR: release_harvest_slot succeeded while bridge lease active\n");
        rec.stop();
        return false;
    }
    sup.bridge_harvest_release_locked(2u, 1u, 0u);
    if (!sup.release_harvest_slot(2u, h1)) {
        rec.stop();
        return false;
    }

    // 4. Concurrent multi-pool Feed -> Grain -> Harvest + bridge lease/release
    std::atomic<bool> workers_ok{true};
    std::thread w1{[&]() {
        for (int iter{0}; iter < 3; ++iter) {
            if (!run_feed_grain_harvest_cycle(sup, 3u, (iter % 2) == 0)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            auto* f = sup.grant_feed_slot(4u);
            if (!f || !sup.commit_feed(4u, f, 32u)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            auto* g = sup.grant_grain_slot(4u);
            if (!g || !sup.commit_grain(4u, g)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            if (!sup.bridge_harvest_acquire_locked(4u, 0u)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            sup.bridge_harvest_release_locked(4u, 0u, 0u);
        }
    }};

    std::thread w2{[&]() {
        for (int iter{0}; iter < 3; ++iter) {
            if (!run_feed_grain_harvest_cycle(sup, 5u, (iter % 2) == 0)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            auto* f = sup.grant_feed_slot(6u);
            if (!f || !sup.commit_feed(6u, f, 48u)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            auto* g = sup.grant_grain_slot(6u);
            if (!g || !sup.commit_grain(6u, g)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            if (!sup.bridge_harvest_acquire_locked(6u, 2u)) {
                workers_ok.store(false, std::memory_order_release);
                return;
            }
            sup.bridge_harvest_release_locked(6u, 2u, 0u);
        }
    }};

    w1.join();
    w2.join();
    rec.stop();
    return workers_ok.load(std::memory_order_acquire);
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path out_dir{"."};
    for (int i{1}; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--out-dir") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "ERROR: --out-dir requires a directory argument\n");
                return 2;
            }
            out_dir = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::printf("Usage: %s --out-dir <directory>\n", argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "ERROR: Unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    std::error_code ec{};
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        std::fprintf(stderr, "ERROR: Cannot create output directory '%s': %s\n",
                     out_dir.string().c_str(), ec.message().c_str());
        return 1;
    }

    const auto chase_lev_path = out_dir / "chase_lev_trace.ndjson";
    const auto supervisor_path = out_dir / "supervisor_trace.ndjson";

    if (!emit_chase_lev_trace(chase_lev_path)) {
        return 1;
    }
    if (!emit_supervisor_trace(supervisor_path)) {
        return 1;
    }
    return 0;
}
