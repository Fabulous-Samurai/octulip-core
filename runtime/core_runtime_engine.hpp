#pragma once

// ============================================================================
// runtime/core_runtime_engine.hpp
//
// Userspace uygulamalar icin OS etkilesiminden arindirilmis Core Runtime Engine.
//   - Bellek Katmani : PinnedMemoryArena (VirtualLock/mlock + pre-fault) +
//                      OctahedralMemorySupervisor (tum petaller ve ilk slab'lar
//                      dogrudan kilitli arena icinde — sifir OS heap!)
//   - Isleme Katmani : WorkStealingRuntime (fiziksel core pinning,
//                      IdlePolicy::Adaptive, yield yok)
//   - RT Guard & Guv : octulip_rt.h C-API (process priority + clock-ovh) +
//                      SentinelTCell (TLA+ dogrulanmis anomali izolasyonu)
//   - Telemetri & AI : DuckDBTelemetryBridge (ayri cold core'da asenkron kayit)
//                      + LinUcbBandit + MemoryPruningEngine
// ============================================================================

#include "backend/memory_os.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "core/work_stealing_runtime.h"
#include "core/topology.h"
#include "c_api/octulip_rt.h"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL && \
    __has_include("ai/bandit.hpp") && __has_include("ai/pruning_engine.hpp") && \
    __has_include("colony/sentinel_tcell.hpp")
#define OCTULIP_HAS_EXPERIMENTAL 1
#include "colony/sentinel_tcell.hpp"
#include "ai/bandit.hpp"
#include "ai/pruning_engine.hpp"
#else
#define OCTULIP_HAS_EXPERIMENTAL 0
#endif
#include "storage/duckdb_telemetry_bridge.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace octulip::runtime {

struct CoreEngineConfig {
    uint32_t requested_workers{0};             // 0 = topolojiye gore otomatik (cold core haric)
    size_t   initial_slab_banks_per_pool{16};  // 8 * 16 * 16KB = 2 MB (+384 KB petal)
    bool     enable_crash_protection{true};
    bool     enable_rt_guard{true};
    bool     boost_worker_priority{true};
    core::IdlePolicy idle_policy{core::IdlePolicy::Adaptive};
    double   bandit_alpha{2.0};
    uint64_t bandit_seed{0xA1C7E1B7E1B7ULL};
    storage::DuckDBBridgeConfig duckdb{};
    };

struct TuningProfile {
    uint32_t ecs_chunk_size{256};
    core::IdlePolicy idle_policy{core::IdlePolicy::Adaptive};
};

class CoreRuntimeEngine {
    static_assert(core::POOL_COUNT <= 8, "POOL_COUNT must fit in 8-bit quarantined_mask_");

    public:
    static constexpr uint32_t kNumTuningArms = 4;
    static constexpr uint32_t kContextDim    = 4; // [ram_util, steal_ratio, latency_norm, miss_norm]

    explicit CoreRuntimeEngine(CoreEngineConfig cfg = {})
    : cfg_(std::move(cfg))
#if OCTULIP_HAS_EXPERIMENTAL
    , bandit_(kNumTuningArms, kContextDim, cfg_.bandit_alpha, cfg_.bandit_seed)
#endif
    {}

    ~CoreRuntimeEngine() {
        shutdown();
    }

    CoreRuntimeEngine(const CoreRuntimeEngine&)            = delete;
    CoreRuntimeEngine& operator=(const CoreRuntimeEngine&) = delete;

    [[nodiscard]] bool initialize() {
        if (initialized_.load(std::memory_order_acquire)) return true;

        if (cfg_.enable_crash_protection) {
            backend::install_crash_protection();
        }

        if (cfg_.enable_rt_guard) {
            octulip_rt_process_enter();
            octulip_rt_clock_begin(&rt_start_ovh_);
        }

        // 1. Tum tulip petalleri + ilk slab banklari icin tek blok kilitli RAM tahsisi
        if (cfg_.initial_slab_banks_per_pool > core::MAX_BANK_COUNT) {
            cleanup_failed_initialize();
            return false;
        }
        const size_t banks_per_pool = core::PETALS_PER_POOL + cfg_.initial_slab_banks_per_pool;
        size_t total_banks = 0;
        if (size_t arena_bytes = 0;
            !checked_mul_size(core::POOL_COUNT, banks_per_pool, total_banks) ||
            !checked_mul_size(total_banks, core::BANK_PAGE_SIZE, arena_bytes) ||
            !pinned_arena_.allocate(arena_bytes)) {
            cleanup_failed_initialize();
            return false;
        }

        // 2. Supervizoru dogrudan PinnedMemoryArena icinde baslat (sifir heap!)
        if (!supervisor_.initialize_in_arena(pinned_arena_.data(),
                                             pinned_arena_.size(),
                                             cfg_.initial_slab_banks_per_pool)) {
            cleanup_failed_initialize();
            return false;
        }

        // 3. Topoloji taramasi: Hot plane vs Cold DuckDB plane ayrimi
        topology_ = core::detect_cpu_topology();
        std::vector<uint32_t> hot_cores = topology_.worker_order;

        int32_t cold_core = cfg_.duckdb.cold_core_id;
        if (hot_cores.size() > 2) {
            if (cold_core < 0) {
                cold_core = static_cast<int32_t>(hot_cores.back());
                hot_cores.pop_back();
            } else {
                const auto configured = static_cast<uint32_t>(cold_core);
                if (const auto it = std::ranges::find(hot_cores, configured); it != hot_cores.end()) {
                    hot_cores.erase(it);
                }
            }
        }

        uint32_t worker_count = cfg_.requested_workers;
        if (worker_count == 0) {
            worker_count = hot_cores.empty() ? 4u : static_cast<uint32_t>(hot_cores.size());
        } else if (!hot_cores.empty()) {
            worker_count = std::min<uint32_t>(worker_count, static_cast<uint32_t>(hot_cores.size()));
        }

        // 4. Work-Stealing Runtime (Hot Plane)
        runtime_ = std::make_unique<core::WorkStealingRuntime>(
            worker_count,
            !hot_cores.empty(),
            core::WorkStealingRuntime::kDefaultInboxCapacity,
            cfg_.idle_policy,
            cfg_.boost_worker_priority
        );
        if (!hot_cores.empty()) {
            runtime_->set_core_map(hot_cores.data(), worker_count);
        }
        runtime_->start();

        // 5. DuckDB Asenkron Telemetri Koprusu (Cold Plane)
        auto db_cfg = cfg_.duckdb;
        db_cfg.cold_core_id = cold_core;
        telemetry_ = std::make_unique<storage::DuckDBTelemetryBridge>(std::move(db_cfg));
        if (!telemetry_->start()) {
            cleanup_failed_initialize();
            return false;
        }

        initialized_.store(true, std::memory_order_release);
        return true;
    }

    void shutdown() {
        if (!initialized_.exchange(false, std::memory_order_acq_rel)) return;
        if (runtime_) {
            runtime_->wait_idle(0);
            runtime_->stop();
            runtime_.reset();
        }
        if (cfg_.enable_rt_guard) {
            octulip_rt_clock_end(rt_start_ovh_, &rt_end_ovh_, &rt_diag_);
            octulip_rt_process_exit();
        }
        if (telemetry_) {
            telemetry_->stop();
            telemetry_.reset();
        }
        supervisor_.reset();
        pinned_arena_.emergency_release();
    }

    void submit(const core::OctulipTask& task,
                uint32_t worker_id = core::WorkStealingRuntime::kRoundRobin) noexcept {
        if (runtime_) {
            runtime_->submit(task, worker_id);
        }
    }

#if OCTULIP_HAS_EXPERIMENTAL
    // SentinelTCell: Bir havuzda bozulma/anomali tespit edildiginde havuzu karantinaya alir
    bool inspect_and_defend_pool(uint8_t pool_id, bool anomaly_detected) noexcept {
        if (pool_id >= core::POOL_COUNT) return false;
        std::scoped_lock lock(state_mutex_);
        if (anomaly_detected) {
            const auto bit = static_cast<std::byte>(static_cast<uint8_t>(1u << pool_id));
            const uint8_t prev =
                std::atomic_ref<uint8_t>(quarantined_mask_).fetch_or(
                    std::to_integer<uint8_t>(bit), std::memory_order_acq_rel);
            sentinel_.poison_center(pool_id);
            if (sentinel_.extend_tentacles()) {
                sentinel_.scan_centers();
                if (sentinel_.get_tcell_state() == colony::TCellState::Defending) {
                    sentinel_.defend_sphere();
                    ++sentinel_isolations_;
                    return true;
                }
            } else if ((static_cast<std::byte>(prev) & bit) == std::byte{0} &&
                       sentinel_.get_sphere_state() == colony::SphereState::Isolated) {
                ++sentinel_isolations_;
                return true;
            }
        } else if (sentinel_.extend_tentacles()) {
            sentinel_.scan_centers();
        }
        return false;
    }

    bool heal_pool(uint8_t pool_id) noexcept {
        if (pool_id >= core::POOL_COUNT) return false;
        std::scoped_lock lock(state_mutex_);
        const auto bit = static_cast<std::byte>(static_cast<uint8_t>(1u << pool_id));
        const std::byte clear_bit = ~bit;
        const uint8_t prev = std::atomic_ref<uint8_t>(quarantined_mask_)
                                 .fetch_and(std::to_integer<uint8_t>(clear_bit),
                                            std::memory_order_acq_rel);
        if ((static_cast<std::byte>(prev) & bit) == std::byte{0}) return false;
        if ((static_cast<std::byte>(prev) & clear_bit) == std::byte{0}) {
            sentinel_.mitosis();
        }
        return true;
    }
#else
    bool inspect_and_defend_pool(uint8_t pool_id, bool anomaly_detected) noexcept {
        if (pool_id >= core::POOL_COUNT) return false;
        std::scoped_lock lock(state_mutex_);
        if (!anomaly_detected) return false;
        const auto bit_u8 = static_cast<uint8_t>(1u << pool_id);
        const auto bit = static_cast<std::byte>(bit_u8);
        if (const auto prev = static_cast<std::byte>(
                std::atomic_ref<uint8_t>(quarantined_mask_).fetch_or(bit_u8, std::memory_order_acq_rel));
            (prev & bit) == std::byte{0}) {
            ++sentinel_isolations_;
            return true;
        }
        return false;
    }

    bool heal_pool(uint8_t pool_id) noexcept {
        if (pool_id >= core::POOL_COUNT) return false;
        std::scoped_lock lock(state_mutex_);
        const auto bit_u8 = static_cast<uint8_t>(1u << pool_id);
        const auto bit = static_cast<std::byte>(bit_u8);
        const auto prev = static_cast<std::byte>(
            std::atomic_ref<uint8_t>(quarantined_mask_)
                .fetch_and(static_cast<uint8_t>(~bit_u8), std::memory_order_acq_rel));
        return (prev & bit) != std::byte{0};
    }
#endif

    [[nodiscard]] bool is_pool_quarantined(uint8_t pool_id) const noexcept {
        if (pool_id >= core::POOL_COUNT) return false;
        const auto mask = static_cast<std::byte>(
            std::atomic_ref<const uint8_t>(quarantined_mask_).load(std::memory_order_acquire));
        return (mask & static_cast<std::byte>(static_cast<uint8_t>(1u << pool_id))) != std::byte{0};
    }

#if OCTULIP_HAS_EXPERIMENTAL
    [[nodiscard]] uint8_t route_optimal_pool(uint8_t preferred_pool) const noexcept {
        if (preferred_pool >= core::POOL_COUNT) return 0;

        ai::TopologyState state{};
        for (uint8_t p = 0; p < core::POOL_COUNT; ++p) {
            if (is_pool_quarantined(p)) {
                state.pool_occupancy[p] = ai::MemoryPruningEngine::CAPACITY;
                continue;
            }
            const size_t cap = supervisor_.slab_capacity(p);
            const size_t act = supervisor_.slab_active_count(p);
            state.pool_occupancy[p] = (cap > 0)
                ? static_cast<uint16_t>((act * ai::MemoryPruningEngine::CAPACITY) / cap)
                : ai::MemoryPruningEngine::CAPACITY;
        }
        return ai::MemoryPruningEngine::find_optimal_reroute(state, preferred_pool);
    }
#else
    [[nodiscard]] uint8_t route_optimal_pool(uint8_t preferred_pool) const noexcept {
        if (preferred_pool >= core::POOL_COUNT) return 0;

        const bool preferred_quarantined = is_pool_quarantined(preferred_pool);
        const size_t pref_cap = supervisor_.slab_capacity(preferred_pool);
        if (const size_t pref_act = supervisor_.slab_active_count(preferred_pool);
            !preferred_quarantined && pref_cap > 0 && (pref_act * 4) < (pref_cap * 3)) {
            return preferred_pool;
        }

        uint8_t best_pool = preferred_pool;
        double best_occ = 2.0;
        for (uint8_t e = 0; e < 3; ++e) {
            const auto neighbor = static_cast<uint8_t>(preferred_pool ^ (1u << e));
            if (neighbor >= core::POOL_COUNT || is_pool_quarantined(neighbor)) {
                continue;
            }
            const size_t cap = supervisor_.slab_capacity(neighbor);
            const size_t act = supervisor_.slab_active_count(neighbor);
            if (cap == 0 || act >= cap) {
                continue;
            }
            const double occ = static_cast<double>(act) / static_cast<double>(cap);
            if (occ < best_occ) {
                best_occ = occ;
                best_pool = neighbor;
            }
        }
        return best_pool;
    }
#endif

    [[nodiscard]] core::BankPayload* acquire_slab(uint8_t preferred_pool,
                                                  uint8_t* actual_pool_out = nullptr) noexcept {
        if (!initialized_.load(std::memory_order_acquire)) return nullptr;
        std::scoped_lock lock(state_mutex_);
        const uint8_t routed = route_optimal_pool(preferred_pool);
        if (actual_pool_out) *actual_pool_out = routed;
        if (is_pool_quarantined(routed)) return nullptr;
        return supervisor_.grant_slab_slot(routed);
    }

    void release_slab(uint8_t pool_id, core::BankPayload* bank) noexcept {
        if (!initialized_.load(std::memory_order_acquire)) return;
        supervisor_.return_slab_slot(pool_id, bank);
    }

    void record_epoch_telemetry(float observed_p99_us,
                                uint16_t alloc_misses = 0) noexcept {
        if (!initialized_.load(std::memory_order_acquire) || !telemetry_ || !runtime_) return;

        observed_p99_us =
            (std::isfinite(observed_p99_us) && observed_p99_us > 0.0f) ? observed_p99_us : 0.0f;

        const core::RuntimeStats st = runtime_->get_stats();
        uint64_t active_slabs = 0;
        uint64_t cap_slabs    = 0;
        for (uint8_t p = 0; p < core::POOL_COUNT; ++p) {
            active_slabs += supervisor_.slab_active_count(p);
            cap_slabs    += supervisor_.slab_capacity(p);
        }

        const float ram_util = (cap_slabs > 0)
        ? static_cast<float>(active_slabs) / static_cast<float>(cap_slabs)
        : 0.0f;
        const float steal_ratio = (st.total_tasks_executed > 0)
        ? static_cast<float>(st.total_tasks_stolen) / static_cast<float>(st.total_tasks_executed)
        : 0.0f;
        const float latency_norm = std::clamp(observed_p99_us / 100.0f, 0.0f, 1.0f);
        const float miss_norm    = std::clamp(static_cast<float>(alloc_misses) / 16.0f, 0.0f, 1.0f);

        std::array<float, kContextDim> ctx{ram_util, steal_ratio, latency_norm, miss_norm};

        const float reward = 1.0f / (1.0f + observed_p99_us * 0.01f + steal_ratio + static_cast<float>(alloc_misses));

        storage::TelemetrySample sample{};
        sample.timestamp_ns = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        sample.tasks_executed            = st.total_tasks_executed;
        sample.tasks_stolen              = st.total_tasks_stolen;
        sample.failed_steals             = st.failed_steal_attempts;
        sample.supervisor_active_bytes   = active_slabs * core::BANK_PAGE_SIZE;
        sample.supervisor_capacity_bytes = cap_slabs * core::BANK_PAGE_SIZE;
        sample.alloc_misses              = alloc_misses;
        sample.p99_latency_us            = observed_p99_us;
        sample.bandit_reward             = reward;

        {
            std::scoped_lock lock(state_mutex_);
#if OCTULIP_HAS_EXPERIMENTAL
            if (has_prev_ctx_) {
                bandit_.update(current_arm_, prev_ctx_.data(), static_cast<double>(reward));
            }
            current_arm_  = bandit_.choose(ctx.data());
#else
            current_arm_  = 1;
#endif
            prev_ctx_     = ctx;
            has_prev_ctx_ = true;
            sample.sentinel_isolations = sentinel_isolations_;
            sample.bandit_arm = static_cast<int32_t>(current_arm_);
            telemetry_->push_sample(sample);
        }
    }

    [[nodiscard]] int32_t active_bandit_arm() const noexcept {
        std::scoped_lock lock(state_mutex_);
#if OCTULIP_HAS_EXPERIMENTAL
        return has_prev_ctx_ ? bandit_.last_arm() : static_cast<int32_t>(current_arm_);
#else
        return static_cast<int32_t>(current_arm_);
#endif
    }

    [[nodiscard]] TuningProfile active_tuning_profile() const noexcept {
        using enum core::IdlePolicy;
        static constexpr std::array<TuningProfile, kNumTuningArms> kProfiles{{
            {128,  Hot},
            {256,  Adaptive},
            {512,  Adaptive},
            {1024, Eco}
        }};
        std::scoped_lock lock(state_mutex_);
        return kProfiles[static_cast<size_t>(current_arm_) % kNumTuningArms];
    }

    [[nodiscard]] supervisor::OctahedralMemorySupervisor& memory_supervisor() noexcept { return supervisor_; }
    [[nodiscard]] backend::PinnedMemoryArena& pinned_arena() noexcept { return pinned_arena_; }
    [[nodiscard]] core::WorkStealingRuntime& work_runtime() noexcept { return *runtime_; }
    [[nodiscard]] storage::DuckDBTelemetryBridge& telemetry() noexcept { return *telemetry_; }
#if OCTULIP_HAS_EXPERIMENTAL
    [[nodiscard]] ai::LinUcbBandit& bandit() noexcept { return bandit_; }
    [[nodiscard]] const colony::SentinelTCell<core::POOL_COUNT>& sentinel() const noexcept { return sentinel_; }
#endif
    [[nodiscard]] bool is_memory_locked() const noexcept { return pinned_arena_.is_locked(); }
    [[nodiscard]] bool is_arena_backed() const noexcept {
        return initialized_.load(std::memory_order_acquire) && supervisor_.is_arena_backed();
    }
    [[nodiscard]] uint16_t sentinel_isolations() const noexcept {
        std::scoped_lock lock(state_mutex_);
        return sentinel_isolations_;
    }
    [[nodiscard]] uint64_t rt_start_ovh() const noexcept { return rt_start_ovh_; }
    [[nodiscard]] const OctulipRtDiagnosis& rt_diagnosis() const noexcept { return rt_diag_; }

    private:
    static bool checked_mul_size(size_t a, size_t b, size_t& out) noexcept {
        if (a != 0 && b > (~size_t{0}) / a) return false;
        out = a * b;
        return true;
    }

    void cleanup_failed_initialize() {
        initialized_.store(false, std::memory_order_release);
        if (runtime_) {
            runtime_->stop();
            runtime_.reset();
        }
        if (telemetry_) {
            telemetry_->stop();
            telemetry_.reset();
        }
        if (cfg_.enable_rt_guard) {
            octulip_rt_clock_end(rt_start_ovh_, &rt_end_ovh_, &rt_diag_);
            octulip_rt_process_exit();
        }
        supervisor_.reset();
        pinned_arena_.emergency_release();
    }

    CoreEngineConfig cfg_;
    std::atomic<bool> initialized_{false};
    mutable std::mutex state_mutex_;

    backend::PinnedMemoryArena pinned_arena_;
    supervisor::OctahedralMemorySupervisor supervisor_;
    core::CpuTopology topology_{};
    std::unique_ptr<core::WorkStealingRuntime> runtime_;
std::unique_ptr<storage::DuckDBTelemetryBridge> telemetry_;

#if OCTULIP_HAS_EXPERIMENTAL
colony::SentinelTCell<core::POOL_COUNT> sentinel_{};
#endif
uint8_t quarantined_mask_{0};
uint16_t sentinel_isolations_{0};

uint64_t rt_start_ovh_{0};
uint64_t rt_end_ovh_{0};
OctulipRtDiagnosis rt_diag_{};

#if OCTULIP_HAS_EXPERIMENTAL
ai::LinUcbBandit bandit_;
#endif
uint32_t current_arm_{1};
std::array<float, kContextDim> prev_ctx_{};
bool has_prev_ctx_{false};
};

} // namespace octulip::runtime
