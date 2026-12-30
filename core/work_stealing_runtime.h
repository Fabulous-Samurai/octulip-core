#pragma once

#include "chase_lev_deque.h"
#include "task.h"
#include "profiler.hpp"
#include "include/config.hpp" // octulip::core::cpu_relax — TEK TANIM BURADADIR.

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>
#include <cstdint>
#include <cstddef>
#include <stdexcept>

#if defined(_WIN32)
    #include "win_compat.h"   // windows.h + SDK/intrinsic uyum katmani
#elif defined(__linux__)
    #include <pthread.h>
    #include <sched.h>
#endif

namespace octulip::core {

struct RuntimeStats {
    uint64_t total_tasks_executed{0};
    uint64_t total_tasks_stolen{0};
    uint64_t failed_steal_attempts{0};
    uint32_t active_workers{0};
};

// ===========================================================================
// IdlePolicy — worker bos kaldiginda ne yapsin? (v1.8.0 olcum dersleri)
//   Hot      : sabit 8 pause/tur — dedicated core / HFT.
//   Adaptive : zaman bazli grace (kGraceCycles ~100us) + 64'te doyan rampa.
//              VARSAYILAN. Yield YOK (wakeup bandini uretmez).
//   Eco      : 16 tur x 8 pause sonra yield — CPU dostu, wakeup bandı uretir.
// ===========================================================================
enum class IdlePolicy : uint8_t {
    Hot,
    Adaptive,
    Eco
};

// ===========================================================================
// BoundedMpmcRing — D. Vyukov bounded MPMC queue (2011).
// v1.8.0: Inbox (mutex+std::queue yerine). Kilit yok, steady-state heap yok,
// dolulukta dogal backpressure. v1.8.x: empty() eklendi (wait_idle icin).
// ===========================================================================
template <typename T>
class BoundedMpmcRing {
public:
    explicit BoundedMpmcRing(size_t capacity)
        : mask_(validate_capacity(capacity) - 1),
          cells_(std::make_unique<Cell[]>(capacity)) {
        for (size_t i = 0; i < capacity; ++i) {
            cells_[i].seq.store(static_cast<int64_t>(i), std::memory_order_relaxed);
        }
    }

    BoundedMpmcRing(const BoundedMpmcRing&)            = delete;
    BoundedMpmcRing& operator=(const BoundedMpmcRing&) = delete;

    bool push(const T& value) noexcept {
        int64_t pos = enqueue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& cell = cells_[static_cast<size_t>(pos) & mask_];
            const int64_t seq = cell.seq.load(std::memory_order_acquire);
            const intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
            if (dif == 0) {
                if (enqueue_pos_.compare_exchange_weak(pos, pos + 1,
                                                       std::memory_order_relaxed,
                                                       std::memory_order_relaxed)) {
                    cell.value = value;
                    cell.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (dif < 0) {
                return false; // ring DOLU
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }
    }

    bool pop(T& out) noexcept {
        int64_t pos = dequeue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& cell = cells_[static_cast<size_t>(pos) & mask_];
            const int64_t seq = cell.seq.load(std::memory_order_acquire);
            const intptr_t dif = static_cast<intptr_t>(seq) -
                                 static_cast<intptr_t>(pos + 1);
            if (dif == 0) {
                if (dequeue_pos_.compare_exchange_weak(pos, pos + 1,
                                                       std::memory_order_relaxed,
                                                       std::memory_order_relaxed)) {
                    out = cell.value;
                    cell.seq.store(pos + static_cast<int64_t>(mask_) + 1,
                                   std::memory_order_release);
                    return true;
                }
            } else if (dif < 0) {
                return false; // ring BOS
            } else {
                pos = dequeue_pos_.load(std::memory_order_relaxed);
            }
        }
    }

    // v1.8.x: wait_idle icin bosluk kontrolu (iki pozisyonun acquire okumasi)
    [[nodiscard]] bool empty() const noexcept {
        return enqueue_pos_.load(std::memory_order_acquire) ==
               dequeue_pos_.load(std::memory_order_acquire);
    }

private:
    [[nodiscard]] static size_t validate_capacity(size_t capacity) {
        if (capacity == 0 || !std::has_single_bit(capacity)) {
            throw std::invalid_argument("Ring capacity must be a power of 2");
        }
        return capacity;
    }

    struct alignas(64) Cell {
        std::atomic<int64_t> seq;
        T value;
    };

    const size_t mask_;
    const std::unique_ptr<Cell[]> cells_;

    alignas(64) std::atomic<int64_t> enqueue_pos_{0};
    alignas(64) std::atomic<int64_t> dequeue_pos_{0};
};

class WorkStealingRuntime {
public:
    static constexpr size_t kDefaultInboxCapacity = 16384;
    static constexpr size_t kDrainDepth           = 4096;
    static constexpr uint32_t kRoundRobin         = UINT32_MAX;
    static constexpr uint32_t kGraceCycles        = 200;

    explicit WorkStealingRuntime(uint32_t num_workers,
                                 bool pin_cores = false,
                                 size_t inbox_capacity = kDefaultInboxCapacity,
                                 IdlePolicy idle_policy = IdlePolicy::Adaptive,
                                 bool boost_worker_priority = true)
        : workers_(num_workers),
          deques_(num_workers),
          inboxes_(num_workers),
          pow2_workers_(std::has_single_bit(num_workers)),
          worker_mask_(pow2_workers_ ? (num_workers - 1u) : 0u),
          pin_cores_(pin_cores),
          idle_policy_(idle_policy),
          boost_worker_priority_(boost_worker_priority) {
        for (uint32_t i = 0; i < num_workers; ++i) {
            deques_[i]  = std::make_unique<ChaseLevDeque>();
            inboxes_[i] = std::make_unique<Inbox>(inbox_capacity);
        }
        total_executed_.store(0, std::memory_order_relaxed);
        total_stolen_.store(0, std::memory_order_relaxed);
        failed_steals_.store(0, std::memory_order_relaxed);
        in_flight_.store(0, std::memory_order_relaxed);
    }

    ~WorkStealingRuntime() { stop(); }

    // Core map. start()'tan ONCE cagir. worker k -> map[k] mantiksal core.
    void set_core_map(const uint32_t* map, uint32_t count) {
        if (map && count > 0) {
            core_map_.assign(map, map + count);
        } else {
            core_map_.clear();
        }
    }

    [[nodiscard]] const std::vector<uint32_t>& core_map() const noexcept { return core_map_; }

    [[nodiscard]] bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    void start() {
        if (started_.exchange(true, std::memory_order_acq_rel)) return;
        running_.store(true, std::memory_order_release);
        try {
            for (uint32_t i = 0; i < workers_.size(); ++i) {
                workers_[i] = std::jthread([this, i]() {
                    if (pin_cores_) {
                        pin_worker(i);
                    }
                    if (boost_worker_priority_) {
                        boost_this_worker();
                    }
                    worker_main(i);
                });
            }
        } catch (...) {
            stop();
            throw;
        }
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        started_.store(false, std::memory_order_release);
    }

    // =======================================================================
    // v1.8.x: wait_idle — tum kuyruklar bosalana kadar bekler.
    //
    // SOZLESME: cagrilirken AKTIF SUBMIT OLMAMALIDIR (tek-uretici modeli;
    // cagiran thread submit'i birakmis olmali). stop() oncyesi cagrilmali
    // — stop() kuyruktaki isleri sessizce dusurur, wait_idle dusurmaz.
    //
    // Yontem: K=3 fazli quiescence taramasi. "Havada gorev" penceresi
    // (ring.pop ile deque.push arasi ~10 instruction) — confirmed-idle
    // taramasi bu pencereyi pratikte kapatir: havada gorev varsa worker
    // execute edecek ve pencere disinda gorunur bir degisim olusur.
    //
    // Donus: true = quiesced | false = timeout.
    // =======================================================================
    [[nodiscard]] static std::chrono::steady_clock::time_point
    compute_idle_deadline(uint64_t timeout_ns) noexcept {
        namespace ch = std::chrono;
        if (timeout_ns == 0) {
            return ch::steady_clock::time_point::max();
        }
        const auto now = ch::steady_clock::now();
        const auto remaining = ch::steady_clock::time_point::max() - now;
        const uint64_t max_ns = (remaining.count() > 0)
            ? static_cast<uint64_t>(ch::duration_cast<ch::nanoseconds>(remaining).count())
            : uint64_t{0};
        const uint64_t clamped_ns = std::min(timeout_ns, max_ns);
        return now + ch::duration_cast<ch::steady_clock::duration>(
                         ch::nanoseconds(clamped_ns));
    }

    [[nodiscard]] bool all_queues_empty() const noexcept {
        if (in_flight_.load(std::memory_order_acquire) != 0) {
            return false;
        }
        const auto n = static_cast<uint32_t>(workers_.size());
        for (uint32_t i = 0; i < n; ++i) {
            if (!inboxes_[i]->ring.empty() || !deques_[i]->empty()) {
                return false;
            }
        }
        return true;
    }

    // 3-fazli teyit (havada-gorev penceresine karsi)
    [[nodiscard]] bool confirm_quiescence() const noexcept {
        for (int phase = 0; phase < 3; ++phase) {
            cpu_relax();
            if (!all_queues_empty()) {
                return false;
            }
        }
        return true;
    }

    bool wait_idle(uint64_t timeout_ns = 0) const noexcept {
        const auto deadline = compute_idle_deadline(timeout_ns);
        for (;;) {
            if (all_queues_empty() && confirm_quiescence()) {
                return true;
            }
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            cpu_relax();
        }
    }

    bool submit(const OctulipTask& task, uint32_t worker_id = kRoundRobin) noexcept {
        if (workers_.empty() || !running_.load(std::memory_order_acquire)) return false;
        if (worker_id >= workers_.size()) {
            const uint32_t ticket = next_worker_.fetch_add(1, std::memory_order_relaxed);
            worker_id = pow2_workers_
                            ? (ticket & worker_mask_)
                            : (ticket % static_cast<uint32_t>(workers_.size()));
        }
        BoundedMpmcRing<OctulipTask>& ring = inboxes_[worker_id]->ring;
        // Increment before ring.push() release-store so workers cannot decrement first.
        in_flight_.fetch_add(1, std::memory_order_relaxed);
        for (int spins = 0;; ++spins) {
            if (!running_.load(std::memory_order_acquire)) {
                in_flight_.fetch_sub(1, std::memory_order_release);
                return false;
            }
            if (ring.push(task)) {
                return true;
            }
            if (spins < 64) {
                for (int i = 0; i < 16; ++i) cpu_relax();
            } else {
                std::this_thread::yield();
            }
        }
    }

    RuntimeStats get_stats() const noexcept {
        RuntimeStats stats;
        stats.total_tasks_executed  = total_executed_.load(std::memory_order_relaxed);
        stats.total_tasks_stolen    = total_stolen_.load(std::memory_order_relaxed);
        stats.failed_steal_attempts = failed_steals_.load(std::memory_order_relaxed);
        stats.active_workers        = static_cast<uint32_t>(workers_.size());
        return stats;
    }

private:
    struct Inbox {
        explicit Inbox(size_t ring_capacity) : ring(ring_capacity) {}
        BoundedMpmcRing<OctulipTask> ring;
    };

    void pin_worker(uint32_t worker_idx) noexcept {
        uint32_t core = worker_idx;
        if (!core_map_.empty()) {
            if (worker_idx >= core_map_.size()) return;
            core = core_map_[worker_idx];
        }
#if defined(_WIN32)
        if (core >= 64u) return;
        SetThreadAffinityMask(GetCurrentThread(), 1ULL << core);
#elif defined(__linux__)
        if (core >= static_cast<uint32_t>(CPU_SETSIZE)) return;
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(static_cast<int>(core), &cpuset);
        pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
#endif
    }

    void boost_this_worker() const noexcept {
#if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__linux__)
        const int pmin = sched_get_priority_min(SCHED_FIFO);
        const int pmax = sched_get_priority_max(SCHED_FIFO);
        if (pmin >= 0 && pmax >= pmin) {
            const int ceiling = (pmax > pmin) ? (pmax - 1) : pmax;
            sched_param sp{};
            sp.sched_priority = std::clamp(80, pmin, ceiling);
            (void)pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        }
#endif
    }

    bool drain_inbox(ChaseLevDeque& my_deque, Inbox& my_inbox, uint32_t worker_id) {
        bool executed_any = false;
        size_t depth = my_deque.size();
        while (depth < kDrainDepth) {
            OctulipTask t;
            if (!my_inbox.ring.pop(t)) break;
            if (!my_deque.push(t)) {
                execute_task(t, worker_id);
                total_executed_.fetch_add(1, std::memory_order_relaxed);
                executed_any = true;
            } else {
                ++depth;
            }
        }
        return executed_any;
    }

    bool try_steal_task(uint32_t worker_id, uint32_t& steal_rot, OctulipTask& task) {
        const auto n = static_cast<uint32_t>(workers_.size());
        if (n <= 1) return false;
        const uint32_t start = ++steal_rot;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t victim = (worker_id + start + i) % n;
            if (victim == worker_id) continue;
            if (deques_[victim]->steal(task)) {
                execute_task(task, worker_id);
                total_stolen_.fetch_add(1, std::memory_order_relaxed);
                total_executed_.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
        }
        return false;
    }

    static void relax_n(uint32_t count) noexcept {
        for (uint32_t i = 0; i < count; ++i) cpu_relax();
    }

    void handle_idle(int& spin_count, uint32_t& idle_pauses, uint32_t& empty_cycles) noexcept {
        failed_steals_.fetch_add(1, std::memory_order_relaxed);
        switch (idle_policy_) {
        case IdlePolicy::Hot:
            relax_n(8);
            break;
        case IdlePolicy::Adaptive:
            ++empty_cycles;
            if (empty_cycles <= kGraceCycles) {
                relax_n(8);
            } else {
                relax_n(idle_pauses);
                if (idle_pauses < 64) idle_pauses <<= 1;
            }
            break;
        case IdlePolicy::Eco:
        default:
            if (spin_count < 16) {
                relax_n(8);
            } else {
                std::this_thread::yield();
                spin_count = 0;
            }
            ++spin_count;
            break;
        }
    }

    void worker_main(uint32_t worker_id) {
        ChaseLevDeque& my_deque = *deques_[worker_id];
        Inbox& my_inbox         = *inboxes_[worker_id];

        #ifdef OCTULIP_ENABLE_PROFILING
            std::string thread_name = "Worker " + std::to_string(worker_id);
            auto& thread_buf = Profiler::register_thread(thread_name.c_str());
            (void)thread_buf;
        #endif

        thread_local int spin_count = 0;
        uint32_t idle_pauses  = 8;
        uint32_t empty_cycles = 0;
        uint32_t steal_rot = 0;

        while (running_.load(std::memory_order_relaxed)) {
            if (drain_inbox(my_deque, my_inbox, worker_id)) {
                idle_pauses  = 8;
                empty_cycles = 0;
                spin_count   = 0;
            }

            OctulipTask task;
            if (my_deque.pop(task)) {
                execute_task(task, worker_id);
                total_executed_.fetch_add(1, std::memory_order_relaxed);
                spin_count   = 0;
                idle_pauses  = 8;
                empty_cycles = 0;
                continue;
            }

            if (try_steal_task(worker_id, steal_rot, task)) {
                spin_count   = 0;
                idle_pauses  = 8;
                empty_cycles = 0;
                continue;
            }

            handle_idle(spin_count, idle_pauses, empty_cycles);
        }
    }

    void execute_task(const OctulipTask& task, uint32_t worker_id) {
        struct InFlightGuard {
            std::atomic<uint64_t>& counter;
            explicit InFlightGuard(std::atomic<uint64_t>& c) noexcept : counter(c) {}
            InFlightGuard(const InFlightGuard&) = delete;
            InFlightGuard& operator=(const InFlightGuard&) = delete;
            InFlightGuard(InFlightGuard&&) = delete;
            InFlightGuard& operator=(InFlightGuard&&) = delete;
            ~InFlightGuard() noexcept {
                counter.fetch_sub(1, std::memory_order_release);
            }
        };
        const InFlightGuard guard{in_flight_};

        OCTULIP_PROFILE_SCOPE("ExecuteTask");
        if (task.fn) {
            task.fn(task.arg, worker_id);
        }
    }

    std::vector<std::jthread> workers_;
    std::vector<std::unique_ptr<ChaseLevDeque>> deques_;
    std::vector<std::unique_ptr<Inbox>> inboxes_;
    std::atomic<bool> running_{false};
    std::atomic<bool> started_{false};
    std::atomic<uint32_t> next_worker_{0};
    const bool     pow2_workers_;
    const uint32_t worker_mask_;

    bool       pin_cores_;
    IdlePolicy idle_policy_;
    bool       boost_worker_priority_;
    std::vector<uint32_t> core_map_;

    alignas(64) std::atomic<uint64_t> total_executed_;
    alignas(64) std::atomic<uint64_t> total_stolen_;
    alignas(64) std::atomic<uint64_t> failed_steals_;
    alignas(64) std::atomic<uint64_t> in_flight_{0};
};

} // namespace octulip::core
