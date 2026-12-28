Octulip Quick Start
Get your first task dispatched through Octulip in under 5 minutes.

Prerequisites
Windows 10/11 x64
A C++ compiler (MSVC or MinGW-w64 GCC) or Unity 2021+
Your license key (from your itch.io purchase)
Step 1 — Verify the binary
Open a terminal in the package folder:

.\bin\win-x64\octulip.dll   <- this is the core
That's it. One DLL, no dependencies, no installer.

Step 2 — C++: first task
#include "octulip_c_api.h"#include <atomic>#include <thread>void my_task(void* arg, uint32_t worker_id) {    static_cast<std::atomic<int>*>(arg)->fetch_add(1, std::memory_order_relaxed);}int main() {    if (!octulip_verify_license("YOUR-LICENSE-KEY")) return 1;    OctulipRuntimeConfig cfg{};    cfg.num_workers    = 8;    cfg.cpu_policy     = OCTULIP_CPU_AUTO;  // E-cores work, P-cores are yours    cfg.pin_cores      = 1;    cfg.boost_priority = 1;    cfg.idle_policy    = 1;                 // Adaptive    OctulipRuntimeHandle rt = octulip_runtime_create_ex(&cfg);    octulip_runtime_start(rt);    std::atomic<int> done{0};    for (int i = 0; i < 100000; ++i)        octulip_runtime_submit(rt, my_task, &done, 8);  // 8 = round-robin    while (done.load() < 100000) std::this_thread::yield();    octulip_runtime_wait_idle(rt, 1'000'000'000);  // drain before stop    octulip_runtime_stop(rt);    octulip_runtime_destroy(rt);    return 0;}
Compile and link octulip.dll. Done — you just executed 100k tasks across8 cores with zero heap allocation on the hot path.

Step 3 — Unity: drop-in
Copy bin/win-x64/octulip.dll into Assets/Plugins/x86_64/
Copy Unity/OctulipBridge.cs into Assets/
Add the OctulipBridge component to any GameObject
Paste your license key into the component's LicenseKey field
Press Play — the console will print your AUTO core map and RT Guard fingerprint
That's the whole integration.

Step 4 — What to read next
ECS.md — real parallel dispatch over dense arenas
RT_GUARD.md — how to read your machine's fingerprint
DETERMINISM.md — what the measured numbers mean and how they're gated
Troubleshooting
octulip_engine_create returns null -> license not verified first.Call octulip_verify_license before any create* API.
Tasks seem lost at shutdown -> call octulip_runtime_wait_idle beforeoctulip_runtime_stop. stop() discards queued tasks by design;wait_idle drains them.
Numbers look 3x slower than documented -> your machine is frequency-throttled. Run octulip_rt_fingerprint_json and check the "freq" field.
