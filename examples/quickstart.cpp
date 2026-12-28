// ============================================================================
// examples/quickstart.cpp — Octulip Core Quickstart (AGPL-3.0)
//
// Zero license keys required: initializes the AUTO topology core map,
// Tulip Memory Architecture (TMA) engine, and Work-Stealing Runtime,
// submits 100,000 tasks across 8 workers, waits for completion, and exits.
// ============================================================================

#include <atomic>
#include <iostream>
#include <thread>
#include "c_api/octulip_c_api.h"

void heavy_compute_task(void* arg, uint32_t worker_id) {
    auto* counter = static_cast<std::atomic<int>*>(arg);
    (void)worker_id;

    volatile float dummy = 1.0f;
    for (int i = 0; i < 10000; ++i) {
        dummy *= 1.0001f;
    }
    (void)dummy;

    counter->fetch_add(1, std::memory_order_relaxed);
}

int main() {
    std::cout << "=== Octulip Core Quickstart (AGPL-3.0) ===" << std::endl;

    // 1. AUTO core map verification (topology scan, skips SMT siblings)
    {
        OctulipRuntimeConfig cfg{};
        cfg.num_workers    = 8;
        cfg.cpu_policy     = OCTULIP_CPU_AUTO;
        cfg.pin_cores      = 1;
        cfg.boost_priority = 1;
        cfg.idle_policy    = 1; // Adaptive

        OctulipRuntimeHandle auto_rt = octulip_runtime_create_ex(&cfg);
        if (auto_rt) {
            uint32_t map[64];
            const uint32_t n = octulip_runtime_get_core_map(auto_rt, map, 64);
            std::cout << "[+] AUTO core map (" << n << " workers): ";
            for (uint32_t i = 0; i < n; ++i) std::cout << map[i] << ' ';
            std::cout << std::endl;
            octulip_runtime_destroy(auto_rt);
        } else {
            std::cout << "[!] AUTO runtime skipped on this platform" << std::endl;
        }
    }

    // 2. Start TMA Engine
    OctulipEngineHandle engine = octulip_engine_create();
    if (!engine || !octulip_engine_init(engine)) {
        std::cerr << "ERROR: Failed to initialize TMA engine." << std::endl;
        return 1;
    }
    std::cout << "[+] Tulip Memory Architecture (TMA) engine started." << std::endl;

    // 3. Start Work-Stealing Runtime (8 workers)
    OctulipRuntimeHandle runtime = octulip_runtime_create(8, true);
    if (!runtime) {
        std::cerr << "ERROR: Failed to create Work-Stealing runtime." << std::endl;
        octulip_engine_destroy(engine);
        return 1;
    }
    octulip_runtime_start(runtime);
    std::cout << "[+] Work-Stealing Runtime (8 workers) started." << std::endl;

    // 4. Submit 100,000 tasks to worker 0 (other workers steal)
    constexpr int TOTAL_TASKS = 100000;
    std::atomic<int> completed_tasks{0};

    std::cout << "[>] Submitting " << TOTAL_TASKS << " tasks..." << std::endl;
    for (int i = 0; i < TOTAL_TASKS; ++i) {
        octulip_runtime_submit(runtime, heavy_compute_task, &completed_tasks, 0);
    }

    // 5. Wait for completion
    while (completed_tasks.load(std::memory_order_acquire) < TOTAL_TASKS) {
        std::this_thread::yield();
    }
    std::cout << "[+] All tasks completed across 8 workers." << std::endl;

    // 6. Clean shutdown (wait_idle -> stop -> destroy)
    octulip_runtime_wait_idle(runtime, 2'000'000'000ull);
    octulip_runtime_stop(runtime);
    octulip_runtime_destroy(runtime);
    octulip_engine_destroy(engine);

    std::cout << "=== Quickstart OK ===" << std::endl;
    return 0;
}
