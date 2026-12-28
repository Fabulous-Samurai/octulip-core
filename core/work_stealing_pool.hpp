#pragma once

#include "include/config.hpp"
#include <atomic>
#include <array>
#include <cstdint>
#include <vector>
#include <thread>
#include <memory>
#include <mutex>
#include <optional>
#include <random>

namespace octulip::concurrency {

constexpr size_t NUM_WORKERS = 8;
constexpr size_t NUM_BANKS   = 24;
constexpr size_t DEQUE_CAP = 1024;

struct alignas(64) BankTask {
    uint32_t bank_id{0};
    uint32_t start_idx{0};
    uint32_t count{0};
    void (*exec)(uint32_t bank_id, uint32_t start, uint32_t count, void* udata) noexcept {nullptr};
    void* user_data{nullptr};
};

class alignas(64) LockFreeDeque {
private:
    alignas(64) std::atomic<int64_t> bottom_{0};
    alignas(64) std::atomic<int64_t> top_{0};
    BankTask ring_[DEQUE_CAP];

public:
    LockFreeDeque() = default;

    bool push(BankTask task) noexcept {
        int64_t b = bottom_.load(std::memory_order_relaxed);
        int64_t t = top_.load(std::memory_order_acquire);
        if (b - t >= static_cast<int64_t>(DEQUE_CAP)) return false;
        ring_[b & (DEQUE_CAP - 1)] = task;
        std::atomic_thread_fence(std::memory_order_release);
        bottom_.store(b + 1, std::memory_order_relaxed);
        return true;
    }

    std::optional<BankTask> pop() noexcept {
        int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
        bottom_.store(b, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t t = top_.load(std::memory_order_relaxed);

        if (t <= b) {
            BankTask task = ring_[b & (DEQUE_CAP - 1)];
            if (t == b) {
                if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed)) {
                    bottom_.store(b + 1, std::memory_order_relaxed);
                    return std::nullopt;
                }
                bottom_.store(b + 1, std::memory_order_relaxed);
            }
            return task;
        } else {
            bottom_.store(b + 1, std::memory_order_relaxed);
            return std::nullopt;
        }
    }

    std::optional<BankTask> steal() noexcept {
        int64_t t = top_.load(std::memory_order_acquire);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t b = bottom_.load(std::memory_order_acquire);

        if (t < b) {
            BankTask task = ring_[t & (DEQUE_CAP - 1)];
            if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed)) {
                return std::nullopt;
            }
            return task;
        }
        return std::nullopt;
    }
};

class WorkStealingEngine {
private:
    std::vector<std::unique_ptr<LockFreeDeque>> queues_;
    std::array<std::mutex, NUM_WORKERS> dispatch_mutex_{};
    std::vector<std::thread> workers_;
    std::atomic<bool> active_{true};
    std::atomic<uint64_t> finished_tasks_{0};

    void run_worker(size_t id) noexcept {
        std::mt19937_64 rng(0x0C7ULL + id);
        std::uniform_int_distribution<size_t> dist(0, NUM_WORKERS - 1);

        while (active_.load(std::memory_order_relaxed)) {
            auto task = queues_[id]->pop();
            if (!task) {
                size_t victim = dist(rng);
                if (victim != id) task = queues_[victim]->steal();
            }

            if (task) {
                if (task->exec) {
                    task->exec(task->bank_id, task->start_idx, task->count, task->user_data);
                }
                finished_tasks_.fetch_add(1, std::memory_order_relaxed);
            } else {
                OCTULIP_CPU_PAUSE();
            }
        }
    }

public:
    WorkStealingEngine() {
        queues_.reserve(NUM_WORKERS);
        for (size_t i = 0; i < NUM_WORKERS; ++i) {
            queues_.push_back(std::make_unique<LockFreeDeque>());
        }
        workers_.reserve(NUM_WORKERS);
        for (size_t i = 0; i < NUM_WORKERS; ++i) {
            workers_.emplace_back(&WorkStealingEngine::run_worker, this, i);
        }
    }

    ~WorkStealingEngine() {
        active_.store(false, std::memory_order_release);
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }

    bool dispatch(uint32_t bank_id, BankTask task) noexcept {
        if (bank_id >= NUM_BANKS || queues_.size() < NUM_WORKERS) return false;
        task.bank_id = bank_id;
        const size_t queue_idx = bank_id % NUM_WORKERS;
        std::lock_guard<std::mutex> lock(dispatch_mutex_[queue_idx]);
        return queues_[queue_idx]->push(task);
    }

    uint64_t completed() const noexcept {
        return finished_tasks_.load(std::memory_order_relaxed);
    }
};

} // namespace octulip::concurrency
