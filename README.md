# Octulip Core

[![Octulip CI](https://github.com/Fabulous-Samurai/octulip-core/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/Fabulous-Samurai/octulip-core/actions/workflows/ci.yml)
[![RTSan](https://github.com/Fabulous-Samurai/octulip-core/actions/workflows/rtsan.yml/badge.svg?branch=master)](https://github.com/Fabulous-Samurai/octulip-core/actions/workflows/rtsan.yml)
[![Release](https://img.shields.io/badge/release-v2.6.0-0ea5e9.svg)](https://github.com/Fabulous-Samurai/octulip-core/releases/tag/v2.6.0)
[![Live Showcase](https://img.shields.io/badge/showcase-GitHub%20Pages-success.svg)](https://fabulous-samurai.github.io/octulip-core/)
[![C++26](https://img.shields.io/badge/C%2B%2B-26-blue.svg)](#quick-start-c--coreruntimeengine--c-api)
[![Sanitizers](https://img.shields.io/badge/sanitizers-ASan%20%7C%20UBSan%20%7C%20TSan%20%7C%20RTSan-brightgreen.svg)](#cross-platform-sanitizer-matrix)
[![Quality Gate Status](https://sonarcloud.io/api/project_badges/measure?project=Fabulous-Samurai_octulip-core&metric=alert_status)](https://sonarcloud.io/summary/new_code?id=Fabulous-Samurai_octulip-core)
**Sub-microsecond deterministic latency. Model-checker-verified concurrency. One library: memory supervisor + work-stealing + ECS + zero-stall Arrow/DuckDB telemetry + HFT LOB & Flight Telemetry.**

> **Live Showcase:** Explore the interactive telemetry showcase at **[https://fabulous-samurai.github.io/octulip-core/](https://fabulous-samurai.github.io/octulip-core/)** (deployed via `.github/workflows/pages.yml`). Releases starting at **`v2.6.0`** publish **SLSA provenance** attestations via GitHub Releases.

Octulip is a niche systems core, userspace runtime supervisor, and deterministic execution engine built on modern **C++26**, targeting sub-microsecond tail latency and OS-isolated throughput. Designed for **Autonomous Robotics / HIL Simulation, Real-Time DSP, Game Engines, HFT, and Edge-AI Runtimes**.

> **Philosophy:** You shouldn't have to wire a dozen libraries together and optimize them yourself. One clean API — with provable latency budgets, formal verification, and reproducible tests. Every claim below is backed by a measurement or a proof.

---

## Why Octulip?

* **Tulip Memory Architecture (TMA) & OS-Isolated Arena:** 8 Octahedral Tulip pools (3-regular graph, diameter = 3, triple buffering) with `alignas(64)` L1 isolation eliminate false sharing and cross-core L3 contention. In `CoreRuntimeEngine`, all Tulip petals and slab banks live inside a single `VirtualLock` / `mlock`-pinned, pre-faulted arena (**2432 KB** default, zero steady-state OS heap allocation).
* **Tiered Memory Planes (`Hot` / `Cold` / `Frozen`):** Zero-alloc hot petals (`TMA` / `PetalSlabView`), epoch-scoped `ColdArena` / `BufferShieldArena`, and write-once `READ_ONLY` (`VirtualProtect` / `mprotect(PROT_READ)`) `FrozenArena` — verified clean under strict **ASan + UBSan** and **TSan**.
* **Zero-Fragmentation `PetalSlabView<T>`:** Packs small fixed-size POD payloads (64 B – 256 B) into 64B-aligned 16 KB petals, raising memory utilization from **0.39% to 99.61%** at **0.82 ns/item** amortized overhead.
* **Genuinely Lock-Free Job Dispatch:** No `std::mutex` on the execution path. Submit runs on a Vyukov bounded MPMC ring, worker ownership runs on a TLA+-verified Chase-Lev deque, and theft uses rotating offsets with `IdlePolicy::Adaptive` (zero OS `yield()` / `sleep_for()` wakeups on the hot path).
* **Determinism-First Design & Topology-Aware RT Guard:** Workers spawn on topology-aware physical cores (`GetSystemCpuSetInformation` / `OCTULIP_CPU_AUTO` skips SMT siblings, isolates cold telemetry onto LPE/E-cores, and locks hot loops onto P-cores). RT Guard diagnoses true CPU frequency via `clock-ovh` (`RDTSCP+LFENCE`) rather than misleading OS power APIs.
* **Dual-Mode Tulip Supervision (`ADR-0002`):** Single-owner-per-stage pipelines use **`SpscTulipSupervisor`** (`0-CAS`, RMW-free `load(acquire/relaxed)` + `store(release/relaxed)` over dedicated 64B cache lines), while multi-producer/multi-consumer and cross-pool Q3 neighbor swaps retain **`OctahedralMemorySupervisor`**.
* **Zero-Stall DuckDB / Arrow C Data Telemetry & `FlightTelemetry` (`ADR-0003`):** Hot-path RAM activity, steal ratios, Sentinel isolations, and p99 latencies flow through a lock-free `SpscRing` carrying 64B atomic-free POD payloads into an isolated low-priority DuckDB 1.5.6 thread (`threads=1`, `Arrow C Data Interface` batching via `ReusableRamPerfStorage` or `duckdb_appender`). Measured hot-path push cost: **p50 = 31.3 ns / p99 = 38.6 ns**, zero stalls. Public `include/flight_telemetry/` adds a crash-safe `FlightRecorder`, signal-safe `CrashDumper`, and zero-dependency **`MCAP v0` / `Perfetto .pftrace`** exporters.
* **Hardware SIMD (Google Highway) & Archetype ECS:** Platform-independent AVX2/FMA/AES-NI vectorization (**1,806 M entity/s** Vec3 normalization; **28.96 ns/cell** `HardenedCodec`) and zero-copy dense-arena ECS dispatch.

---

## Architectural Genesis: Why "Octulip"?

The name and topology of **Octulip** (**Octahedral** + **Tulip**) are not a metaphor, but a direct topological isomorphism inspired by classical **spherical pendentives** (*pandantif*) in dome architecture.

In structural architecture, a pendentive is a curved spherical triangle that resolves a fundamental geometric incompatibility: transferring massive load from a rigid square base into a continuous circular dome without corner stress fractures. Modern multicore memory hierarchies face an analogous conflict in flat Euclidean address spaces—where concurrent cross-core regions cannot overlap or hand off payloads in linear RAM without incurring `memcpy` stalls, cache-line bouncing, or false sharing.

Octulip resolves this in userspace by folding the flat memory plane along the `+z` dimension:

1. **Euclidean Overlap $\rightarrow$ Zero-Copy `PetalSwap`:** Where flat memory regions would otherwise collide in a 2D linear layout, their boundaries are lifted into atomic **pointer-swaps** across `alignas(64)` L1-isolated banks—turning spatial copying into an $\mathcal{O}(1)$ dimensional handoff (`22.7 ns` p50).
2. **Curved Pendentives $\rightarrow$ Tulip Petals (`PetalSlabView<T>`):** Bending three spherical triangles inward along the `+z` axis forms a **Tulip** petal geometry, packing fixed-size POD payloads into 16 KB slabs at **99.61%** utilization with zero heap fragmentation.
3. **Closed Dome $\rightarrow$ Octahedral `AtomicOrbitModel`:** Interlocking 8 folded Tulip pools by their vertices closes the surface into a **3-regular octahedral graph** ($\deg(v) = 3$, diameter $D = 3$) whose pool centroids lie on a uniform sphere—bounding cross-core coherence invalidations locally while guaranteeing formally verified liveness (`AtomicOrbitModel.tla`).

---

## Design Philosophy: The Brain, Not a Replacement Muscle

General-purpose allocators like `mimalloc`, `jemalloc`, and `tcmalloc` provide the **muscle** for arbitrary, dynamic memory management. **Octulip provides the deterministic brain on top**:

* **Hot (`TMA` / `PetalSlabView`):** Fixed-size, zero-allocation, `VirtualLock`/`mlock`-pinned memory with core-isolated `SpscRing` handoffs for sub-microsecond hot paths.
* **Cold (`ColdArena` / `BufferShieldArena`):** Fast epoch/scene-scoped bump arenas with bulk `reset()`.
* **Frozen (`FrozenArena`):** Write-once, `READ_ONLY` (`VirtualProtect`/`mprotect`) storage for static tables, configs, and model weights.
* **Explicit Fallback:** Workloads outside the deterministic envelope cleanly delegate to upstream allocators (`mimalloc`/default) without compromising hot-path guarantees.

### Non-Goals
Octulip is **not** a general-purpose `malloc` replacement. It does not compete on arbitrary-size, unpredictable-lifetime heap fragmentation workloads.

---

## Measured Performance (v2.0.x – v2.6.0)

**Platform & Methodology:** Intel Core Ultra 7 255U (Arrow Lake-U hybrid: P-cores + E-cores + LPE-cores, TSC = 3.264 GHz), Windows 11 bare-metal, Clang 23.1.5 (`-std=c++26 -O3 -march=native`). Timing: serialized `RDTSCP + LFENCE` (cycle-based, `DoNotOptimize` barriers); hardware microarchitectural counters collected via **Intel VTune Profiler 2026.2 (`uarch-exploration`)**. Historical `v2.0.x–v2.4.0` sector baselines are preserved alongside `v2.5` RMW-free and `v2.6.0` observability/IPC measurements.

### 1. Industry Micro-Benchmark Comparison (1M Iterations, Cross-Core)

| Workload Suite | Implementation / Library | p50 (ns) | p99 (ns) | p99.9 (ns) | p99.99 (ns) | RSS (KB) | p99.9 Speedup |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| **1. 16 KB Handoff** | **Octulip TMA PetalSwap** | **22.7** | **23.6** | **29.1** | **182.3** | **14,700** | **1.0× (Baseline)** |
| | `mimalloc v3.7.2` (Cross-Core) | 92.5 | 379.3 | 491.1 | 5,217.6 | 16,388 | 16.9× slower |
| | `malloc + memcpy` (Cross-Core) | 512.0 | 749.1 | 1,178.0 | 12,106.6 | 16,988 | 40.5× slower |
| | `std::pmr::synchronized_pool` | 1,407.8 | 14,300.2 | 29,016.6 | 164,648.7 | 18,236 | 997.1× slower |
| **2. Task Dispatch** | **Octulip Lock-Free Ring** | **34.0** | **41.1** | **46.6** | **76.3** | **16,988** | **1.0× (Baseline)** |
| | `moodycamel::ConcurrentQueue v1.0.5` | 67.7 | 157.5 | 240.5 | 443.9 | 17,800 | 5.2× slower |
| | `std::mutex + std::deque` | 42.9 | 9,596.7 | 14,016.2 | 20,298.8 | 17,268 | 300.8× slower |
| **3. Telemetry Push** | **Octulip 64B SpscRing (Zero-Stall)** | **265.3** | **425.3** | **468.1** | **3,724.0** | **17,268** | **1.0× (Baseline)** |
| | `spdlog v1.17.0` (Async Overrun) | 230.1 | 5,471.3 | 9,282.4 | 37,830.2 | 17,388 | 19.8× slower |

### 2. Real DeepMind MuJoCo 4.1.0 Closed-Loop Evaluation (`Humanoid`, `nq=28, nv=27, nu=21`)

End-to-end Physics (`mj_step`) → PD Control → Telemetry pipeline over **50,000 steps** (+ 10,000 warmup, uniform `MAX_INFLIGHT=24` backpressure across all stacks):

| Full Software Stack | kSteps/s | p50 (ns) | p99 (ns) | p99.9 (ns) | p99.99 (ns) | >5 µs Misses | RSS (KB) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Octulip FullStack (TMA + Ring + 64B)** | **36.5** | **127.1** | **181.7** | **2,665.5** | **20,032.6** | **19 (0.04%)** | **11,792** |
| Industry Best (`mimalloc + moodycamel + spdlog`) | 36.7 | 235.6 | 486.2 | 5,900.2 | 32,291.7 | 55 (0.11%) | 11,796 |
| STD Pool (`std::pmr + moodycamel + spdlog`) | 36.1 | 225.2 | 476.1 | 6,599.4 | 135,962.9 | 61 (0.12%) | 11,932 |
| Legacy (`malloc + std::mutex + spdlog`) | 35.4 | 596.5 | 8,452.7 | 21,745.8 | 118,554.5 | 1,365 (2.73%) | 11,960 |

* **Isolated P-Core Intel VTune TMAM Validation (100,000 MuJoCo Steps):** Compared against `mimalloc + moodycamel + spdlog`, Octulip reduces cross-core **L3 Bound contention by 7.0×** (`2.1% → 0.3%`), cuts **Bad Speculation by 4.82×** (`5.3% → 1.1%`), executes **8.9% fewer retired instructions** on P-cores (`28.58B` vs. `31.38B`), and eliminates E-core background leakage (`0.08%` vs. `9.01%`).

### 3. HFT Limit Order Book: Dense Full-Stack A/B & Sparse `Bitmap2L` (200,000 Orders)

Evaluated with `OctulipLobT<bool UseBitmap2L>` (`Linear` default vs. 2-level 64-bit `tzcntq`/`lzcntq` bitmap) on `Core 1` (hot) + `Core 12` (cold) with exact differential matching across all stacks (`Dense: 64757/36354`, `Sparse: 63186/37073`):

**A. Full-Stack Dense Pipeline (`octulip_hft_lob_bench.cpp`, `normal(0, 12)`):**

| Stack (Dense `normal(0, 12)`) | p50 (ns) | p99 (ns) | p99.9 (ns) | p99.99 (ns) | max (ns) | M_ord/s | RSS (KB) |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **`Octulip_LOB_FullStack` (`Linear`)** | **249.1** | **421.6** | **626.2** | **2,027.3** | **12,528.7** | **5.44** | 30,332 |
| `Octulip_LOB_Bitmap2L` (`tzcntq`/`lzcntq`) | 262.3 | 436.0 | 925.6 | 8,671.4 | 23,797.7 | 3.64 | 30,340 |
| `Baseline_mimalloc_SpscRing` | 258.6 | 556.1 | 1,475.2 | 19,814.4 | 108,878.1 | 3.47 | 24,112 |
| `Baseline_mimalloc_Quill` (4,800 drop) | 99.3 | 1,687.5 | 2,358.5 | 31,287.1 | 537,802.6 | 2.82 | 34,028 |
| `StdLib_LOB_O1Cancel` | 264.1 | 716.9 | 1,522.4 | 27,248.7 | 143,926.6 | 3.08 | 34,996 |
| `ModernCpp_mimalloc_spdlog` | 455.6 | 3,687.0 | 11,729.7 | 76,227.6 | 622,946.5 | 1.43 | 34,152 |
| `Legacy_malloc_mutex_spdlog` | 324.1 | 4,168.6 | 15,624.1 | 59,125.3 | 539,166.0 | 1.56 | 35,092 |

**B. Isolated Sparse vs. Dense Regime (`octulip_sparse_lob_bench.cpp`, `PRICE_LEVELS = 2048`):**

| Regime | Variant | p50 (ns) | p99 (ns) | p99.9 (ns) | p99.99 (ns) | max (ns) | M_ord/s |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| Dense (`σ=12`) | `Linear` | 93.8 | 205.3 | 323.8 | 1,064.7 | 11,439.5 | 13.51 |
| Dense (`σ=12`) | `Bitmap2L` | **32.2** | **162.4** | **286.5** | **391.2** | **4,716.0** | **26.42** |
| Sparse (`±300..900`) | `Linear` | 106.9 | 1,160.2 | 1,864.3 | 5,434.5 | 45,823.4 | 6.04 |
| Sparse (`±300..900`) | `Bitmap2L` | **33.4** | **184.1** | **311.6** | **1,033.7** | **18,081.7** | **24.19** |

* **Decision Gate:** Because `Bitmap2L` adds `+73` instructions / `+12` branches (`267` vs. `340` insns, `35` vs. `47` `j*`, `0` `callq`, `8` `tzcnt/lzcnt`) on the dense full stack, **`OctulipLobT<false>` (`Linear`)** remains the default dense path, while **`OctulipLobT<true>` (`Bitmap2L`)** is exposed as a compile-time opt-in policy delivering **4.00× throughput** and **5.98× lower `p99.9`** on sparse books.

### 4. Internal Component & SIMD Benchmarks

| Component | p50 | p99 | Throughput / Notes |
| :--- | ---: | ---: | :--- |
| **Ping-Pong Allocator — clear (`swap_banks()`)** | 62.5 ns | 65.3–74.4 ns | Default multi-consumer contract |
| **Ping-Pong Allocator — no-clear (`swap_banks(false)`)** | 28.8 ns | 30.0–30.9 ns | Single-consumer pattern; ~2.2× faster |
| **PetalSlabView\<T\> (64B / 128B / 256B)** | — | — | **99.61% / 99.22% / 98.44%** utilization (**0.82–2.65 ns/item**) |
| **DuckDB Async Telemetry (`push_sample`)** | 31.3 ns | 38.6 ns | 64B POD SPSC ring → `duckdb_appender` (0 stalls) |
| **HardenedCodec (2-round CTR AES-NI + `128→64` XOR fold)** | 28.96 ns/cell | — | 48/48 byte tamper rejection (hot-path masking) |
| **Contextual Bandit `choose` (`k=8, d=16`)** | 141.9 ns | 148.9 ns | 16 KB L1-resident, deterministic |
| **Idle dispatch RTT (`submit → execute`)** | 418.5 ns | 773.0 ns | 8 workers, ping-pong |
| **Engine throughput (uninstrumented, 1M tasks)** | — | — | **9.87–9.95 M tasks/s**, 0 lost / 0 duplicated |
| **Highway `NormalizeVec3SOA` (1M entities)** | — | — | **1,806 M entity/s** (0.55 ns/entity) |

### 4b. Core v2.4.0 A/B Micro-Optimization Benchmarks (Adopted Changes)

Measured on Windows 11 bare-metal (`clang++ -std=c++26 -O3 -maes -mpclmul -mavx2 -mfma`, two independent runs):

| Optimization | Baseline | Optimized | Measured Gain | Adopted? |
| :--- | :--- | :--- | :--- | :---: |
| **`Seqlock<OctulipTelemetrySnapshot>` (56B) Single-Line 64B Layout** (`1W-2R`) | `128B` split lines: `W=136.6–143.6 M/s`, `R_ok=3.29–3.72 M/s`, `retry=90.3–92.0%` | `64B` single line: `W=170.3–175.9 M/s`, `R_ok=34.23–51.94 M/s`, `retry=24.8–35.9%` | **10.4–14.0×** reader throughput, **+18.5–28.8%** writer throughput | ✅ (`sizeof(T) <= 56`) |
| **`WorkStealingRuntime` Power-of-2 Bitmask Dispatch** (`n=8`, 200M iters) | `idx % n`: `5.24–6.62 ns/op` | `ticket & mask`: `1.12–1.29 ns/op` (`n=6`: `0.98–0.99×`) | **4.69–5.13×** faster | ✅ |
| **`BoundedMpmcRing<OctulipTask>::Cell` `alignas(64)` Padding** (2M items, Run 2) | `32B` cell: `1P/1C 75.4`, `2P/2C 10.9`, `4P/4C 8.6 M/s` | `64B` cell: `1P/1C 112.8`, `2P/2C 14.8`, `4P/4C 12.5 M/s` | **1.37–1.50×** across contention levels (Run 1 `2P/2C`: `2.11×`) | ✅ |
| **`Q3` Hypercube XOR Neighbor Lookup** (`p ^ (1 << e)`, 200M iters) | Table `OCTAHEDRAL_ADJACENCY`: `3.22–3.24 ns/op` | XOR: `2.65–2.69 ns/op` (exact same neighbor set) | **17.0–17.5%** faster | ✅ |

> [!NOTE]
> Uncontended single-thread `Seqlock` cost shifted slightly (`pub 1.00–1.11 → 1.35–2.01 ns`, `rd 0.60–0.75 → 1.17–1.75 ns`), while cross-core `1W-2R` contention improved by an order of magnitude due to single-cache-line coherence transfer. All four optimizations passed Windows GTest (`TieredMemory`, `WorkStealing`, `CoverageGaps`, `sprint2_supervisor_tests`) and Debian WSL2 Clang `TSan` with zero races and zero torn reads.

### 4c. Core v2.5 RMW-Free Primitives & Tail-Latency Benchmarks

| Primitive / Mode | Platform | Key Measured Results | Notes |
| :--- | :--- | :--- | :--- |
| **`SpscTulipSupervisor`** (`0-CAS`, RMW-free) | Windows 11 bare-metal | `p50=21 ns`, `p99.9=38 ns`, `19.87 Mcyc/s` (1T) | `MultiOwner` Q3 retained: `51 ns` |
| **`SpscTulipSupervisor`** (`0-CAS`, RMW-free) | WSL2 Linux | `p50=25 ns`, `p99.9=102 ns`, `17.96 Mcyc/s` (1T) | `MultiOwner` Q3 retained: `68 ns` |
| **`SingleHopRing<T>`** (56B inline-turn SPSC) | WSL2 Linux | `p50=53 ns` vs `rigtorp::SPSCQueue v1.1` `103 ns`; `stream=335.10` vs `282.69 Mops/s` | Zero-copy inline turn |
| **`SingleHopRing<T>`** (56B inline-turn SPSC) | Windows P→E (`10/2`) | `p50=80 ns` vs `rigtorp::SPSCQueue v1.1` `120 ns` | Cross-cluster P→E |
| **`Seqlock`** (`1W-2R`) | Windows 11 bare-metal | `p99.99=281 ns` vs `std::mutex` `35,711 ns` | Single-line 64B layout |
| **`Seqlock`** (`1W-2R`) | WSL2 Linux | `p99.99=314 ns` vs `std::mutex` `32,687 ns` | Single-line 64B layout |

### 5. Zero-Overhead Tracy Profiler E2E & Windows Userspace Max-Perf

> [!IMPORTANT]
> When `OCTULIP_ENABLE_TRACY=OFF` (the default), every macro in `include/telemetry/octulip_trace.h` compiles away to `((void)0)` — zero runtime or binary overhead.

Evaluated with an archived local Tracy harness (`octulip_tracy_e2e_demo.cpp`, not bundled in this repository) across two isolated threads (`Octulip::HotCore` pinned to **P-core 2** with `THREAD_PRIORITY_TIME_CRITICAL` vs. `Octulip::ECoreTelemetry` pinned to **E-core 12** with `THREAD_PRIORITY_BELOW_NORMAL`), comparing default Windows pacing against userspace max-perf tuning (`timeBeginPeriod(1)` + `HIGH_PRIORITY_CLASS` + `--warmup-frames=200` + `--delay-ms=0`):

| Zone (`tracy-csvexport`) | Default `mean / min` | Max-Perf `mean / min` | Default `max / std` | Max-Perf `max / std` | Speedup (Mean / Tail) |
| :--- | ---: | ---: | ---: | ---: | :---: |
| **`LOB::MatchBatch`** | 1,845 / 543 ns | **549 / 417 ns** | 111,565 / 3,626.5 ns | **6,459 / 271.3 ns** | **3.36× / 17.27×** |
| **`PetalSlab::Allocate`** | 1,235 / 162 ns | **109 / 42 ns** | 143,590 / 4,772.2 ns | **11,051 / 377.9 ns** | **11.33× / 12.99×** |
| **`BufferShield::RotateOrGuard`** | 566 / 106 ns | **113 / 24 ns** | 52,869 / 1,808.8 ns | **6,371 / 200.0 ns** | **5.01× / 8.30×** |
| **`Telemetry::PushSnapshot`** | 472 / 91 ns | **234 / 68 ns** | 22,452 / 1,078.4 ns | **15,469 / 658.3 ns** | **2.02× / 1.45×** |

<details>
<summary><strong>Reproduce Tracy E2E (Archived Local Harness)</strong></summary>

```powershell
# Historical CLI invocation used with the archived local octulip_tracy_e2e_demo.cpp harness
cmake -S . -B build-tracy -DCMAKE_BUILD_TYPE=Release -DOCTULIP_ENABLE_TRACY=ON
cmake --build build-tracy --target octulip_tracy_e2e_demo -j2
.\build-tracy\octulip_tracy_e2e_demo.exe --frames=2000 --warmup-frames=200 --delay-ms=0 --spin-us=50
```

</details>

### 6. v2.6.0 Flight Observability, `MCAP`/`Perfetto` & Zero-Copy Arrow-DuckDB Bridge

* **Flight-Test Console (`examples/flight_console/`, zero Node/npm deps):** Single C++26 localhost server (`octulip_flight_console --port 8787 --web-dir examples/flight_console/web`) with symmetric zero-strawman Octulip vs. Ghost Baseline HIL physics, alternating tick order, non-zero P-core pinning (`--hil-core 2`), isolated `SIGSEGV`/VEH crash worker → FNV-1a64 `CrashDumper`, and **MCAP v0** (`foxglove-layout.json`) + **Perfetto `.pftrace`** exports.
  * **Core 2 Pinned Live HIL (`CALM`, `n=43`):** Octulip `p50 800 ns` / `p99 5.4 µs` vs. Ghost `p50 700 ns` / `p99 9.7 µs` (**1.80×** tighter tail).
  * **Core 2 Pinned Live HIL (`CHURN`, `n=47`):** Octulip `p50 400 ns` / `p99 4.7 µs` vs. Ghost `p50 800 ns` / `p99 14.0 µs` (**2.00×** lower p50, **2.98×** tighter tail).
* **Zero-Dep Arrow C Data Interface ↔ DuckDB 1.5.6 (`include/telemetry/arrow_c_data.hpp`):** `ReusableRamPerfStorage` eliminates per-chunk heap allocations across `100,000` `TelemetrySample` rows (`MEDIAN(3)` after warmup): **38.55 ms (2.59 M-rows/s)** vs. Row-by-Row Appender **42.55 ms (2.35 M-rows/s)** — **`1.104×` speedup** with **0 ns** Hot-Plane overhead and native DuckDB/Polars/PyArrow compatibility.
* **Cross-Process ROS 2 Jazzy / SHM IPC Matrix (Ubuntu 24.04 CI, AMD EPYC 9V74, `5,000` iters, `250` warmup, run `53190811844`):**

| IPC Stack | p50 (ns) | p99 (ns) | p99.9 (ns) | Heap Allocs | Octulip Advantage (p50) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| **Octulip SHM ZeroCopy** | **321** | **360** | **380 – 2,574** | **0** | **1.0× (Baseline)** |
| `iceoryx2 v0.11.0` ZeroCopy | 1,252 – 1,292 | 1,382 – 1,412 | 10,415 – 16,874 | 0 | **3.9× – 4.0×** |
| `Serialized MutexCopy` | 1,863 – 1,902 | 4,707 – 5,167 | 14,562 – 15,573 | 10,000 | **5.8× – 5.9×** |
| ROS 2 Jazzy `rmw_zenoh_cpp` | 24,296 | 36,885 | 64,465 | 10,000 | **75.7×** *(p99.9: **169.6×**)* |
| ROS 2 Jazzy `rmw_fastrtps_cpp` | 35,582 | 48,121 | 97,975 | 10,000 | **110.8×** |

---

## Core Architecture & Open-Core Modularity

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/architecture-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/architecture-light.svg">
  <img alt="Octulip Core Architecture" src="docs/architecture-light.svg">
</picture>

> Source: [`docs/architecture.d2`](docs/architecture.d2) — regenerated via `d2 --theme=200` (dark) / `--theme=0` (light). A hand-drawn presentation variant is available at [`docs/architecture-sketch.svg`](docs/architecture-sketch.svg).

<details>
<summary><strong>Additional Architecture Diagrams (TieredMemory &amp; LOB Policy Gate)</strong></summary>

**Tiered Memory Planes (`Hot` / `Cold` / `Frozen`)**
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/tiered_memory-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/tiered_memory-light.svg">
  <img alt="Octulip Tiered Memory Planes" src="docs/tiered_memory-light.svg">
</picture>

*Sources: [`docs/tiered_memory.d2`](docs/tiered_memory.d2) · [`docs/tiered_memory-sketch.svg`](docs/tiered_memory-sketch.svg) · [`docs/tiered_memory.excalidraw`](docs/tiered_memory.excalidraw)*

**HFT LOB Compile-Time Policy Gate (`Linear` vs. `Bitmap2L`)**
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/lob_decision-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="docs/lob_decision-light.svg">
  <img alt="Octulip LOB Decision Gate" src="docs/lob_decision-light.svg">
</picture>

*Sources: [`docs/lob_decision.d2`](docs/lob_decision.d2) · [`docs/lob_decision-sketch.svg`](docs/lob_decision-sketch.svg) · [`docs/lob_decision.excalidraw`](docs/lob_decision.excalidraw)*

</details>

> [!NOTE]
> All cross-plane handoffs use fixed-size 64B POD snapshots over lock-free `SpscRing` buffers — background analytics, DuckDB flushes, and Tracy telemetry never block or allocate on the hot path.

* **Hot Plane (Userspace Deterministic):** `PinnedMemoryArena` (`VirtualLock` / `mlock` + pre-fault) → **`SpscTulipSupervisor`** (`0-RMW` single-owner default per `ADR-0002`) or **`OctahedralMemorySupervisor`** (MPMC / cross-pool Q3 neighbor swaps) → `PetalSlabView<T>` → `WorkStealingRuntime` (`IdlePolicy::Adaptive`, topology-pinned) → `SentinelTCell` (TLA+-verified anomaly isolation + mitosis).
* **Cold / Analytics Plane:** Isolated core (`THREAD_PRIORITY_BELOW_NORMAL`, LPE/E-core pinned) running `DuckDBTelemetryBridge` (`SET threads TO 1`, zero-dep **Arrow C Data Interface** `ReusableRamPerfStorage` → DuckDB 1.5.6 or `duckdb_appender`), `ColdArena`/`FrozenArena`, and modular cold-core decision extensions (`LinUcbBandit`).
* **Public Flight Telemetry & Observability (`ADR-0003`):** Promoted into `include/flight_telemetry/` and `examples/flight_console/`, adding crash-safe `FlightRecorder`, signal-safe `CrashDumper`, and zero-dependency **`MCAP v0` / `Perfetto .pftrace`** exporters.

| Edition / Layer | Included Modules | Target Use Case |
| :--- | :--- | :--- |
| **Octulip Core (`octulip-core`, `AGPL-3.0`)** | `PinnedMemoryArena`, `SpscTulipSupervisor` (0-RMW) & `OctahedralMemorySupervisor` (MPMC/Q3), `PetalSlabView<T>`, `ColdArena`/`BufferShieldArena`/`FrozenArena`, Lock-Free MPMC/SPSC/`SingleHopRing` primitives, Work-Stealing Runtime, `SentinelTCell`, Cross-Process `ShmArena`/`ShmSeqlockChannel`/`ShmSpscChannel` (`include/ipc/`), `FlightTelemetry` (`FlightRecorder` + `CrashDumper` + `MCAP`/`Perfetto` exporters), `Arrow C Data Interface` ↔ DuckDB 1.5.6 bridge, `Flight-Test Console` (`examples/flight_console/`), `Octulip::octulip_core` CMake target, TLA+ & Lean 4 Specs | Deterministic C++26 memory, IPC, observability & concurrency backbone |
| **Commercial / Separate Boundary** | Vertical domain adapters, commercial licensing, and non-public research artifacts kept outside the `octulip-core` allowlist (`ADR-0001` / `ADR-0003`) | Domain-specific enterprise & vertical integrations |

---

## Formal Verification & Cross-Platform Sanitizer Validation

### GitHub Actions CI/CD & ARM64 Weak-Memory Soak Matrix

Continuous validation runs on GitHub Actions (`.github/workflows/ci.yml` on every push/PR + `.github/workflows/arm64-soak.yml` via `workflow_dispatch`):

| Workflow / Job | Runner / Toolchain | Scope | Status / Result |
| :--- | :--- | :--- | :---: |
| `Linux (ASan+UBSan)` | `ubuntu-latest` (Clang) | Full `ctest -LE wcet` (`detect_leaks=1`, `halt_on_error=1`) | ✅ PASS (`ci.yml`) |
| `Linux (TSan)` | `ubuntu-latest` (Clang) | Full `ctest -LE wcet` (`second_deadlock_stack=1`) | ✅ PASS (`ci.yml`) |
| `Clang 20 RTSan (Non-Blocking)` | `ubuntu-24.04` (`clang++-20 -fsanitize=realtime`) | `OCTULIP_NONBLOCKING` across 7 hot paths (`SpscTulipSupervisor`, `OctahedralMemorySupervisor`, `SingleHopRing`, `Seqlock`, `ReorderBuffer`, `FlightRecorder`, `PetalSlabView`) + negative `malloc` trap (`rtsan.yml`, public run [`53196185083`](https://github.com/Fabulous-Samurai/octulip-core/actions/runs/53196185083) / private run `53196162942`) | ✅ PASS (`rtsan.yml`) |
| `Linux ARM64 (FlightTelemetry OFF/ON)` | `ubuntu-24.04-arm` (Clang, Release) | Full `ctest -LE wcet` matrix on native `aarch64` | ✅ PASS (`ci.yml`) |
| `TLA+ / TLC2 Model Checking` | `ubuntu-latest` (OpenJDK + `tla2tools.jar`) | All 6 positive models (`exit 0`) + `ChaseLevBuggy` negative control (`exit 12`) | ✅ Automated (`ci.yml`) |
| `Lean 4 Machine-Checked Core Proofs` | `ubuntu-latest` (Lean `v4.37.1`, `lake build`) | **9 open-core modules, 68 theorems, `0 sorry`/`admit`/`axiom`** *(separate private boundary: `LicenseV2.lean`, 20 theorems)* | ✅ PASS (`ci.yml`) |
| `GenMC (RC11 v0.20.0)` | `ubuntu-24.04` (`genmc -rc11`) | `5/5` drivers: `Seqlock<56B>`, `SpscRing`, `ChaseLevDeque` (`pop()` `P0982R1`), `spsc_tulip` (`42,986` execs), `single_hop` (`50` execs) | ✅ PASS (`genmc.yml`) |
| `fetchcontent-header-only` / `install-smoke` | `ubuntu-latest` (`OCTULIP_HEADER_ONLY=ON`) | Zero-dep `Octulip::octulip_core` `FetchContent` + `find_package(Octulip)` (`v2.6.0` clean install layout) | ✅ PASS (`ci.yml`) |
| `SonarCloud` | `ubuntu-latest` (Clang + per-binary `llvm-cov`) | **`Quality Gate: OK`**, **`95.5%` line coverage** (`.github/scripts/merge_llvm_cov.py`, commit `be174e0`) | ✅ PASS (`ci.yml`) |
| `GitHub Pages Showcase` | `ubuntu-24.04` (`docs/site`) | Static showcase deployed to [`fabulous-samurai.github.io/octulip-core`](https://fabulous-samurai.github.io/octulip-core/) | ✅ PASS (`pages.yml`) |
| **ARM64 Soak (`Release-O3`, `30s/stage`)** | `ubuntu-24.04-arm` (ARM **Neoverse-N2**, 2 vCPU) | `soak_arm64_weak_memory` ([run `52257540737`](https://github.com/Fabulous-Samurai/octulip/actions/runs/52257540737), commit `a18c465f`) | ✅ **4/4 PASS** |
| **ARM64 Soak (`TSan`, `15s/stage`)** | `ubuntu-24.04-arm` (ARM **Neoverse-N2**, 2 vCPU) | `soak_arm64_weak_memory` ([run `52257540737`](https://github.com/Fabulous-Samurai/octulip/actions/runs/52257540737), commit `a18c465f`) | ✅ **4/4 PASS** (0 races) |

**GenMC RC11 Weak-Memory Catch & Fix (`ChaseLevDeque::pop()`, `P0982R1`):**

> [!TIP]
> **Real bug caught & fixed by `genmc -rc11` (`v0.20.0`, CI run `52590194649`, 10 executions, `0.15 s`):** `ChaseLevDeque::push()` published elements with `bottom_.store(b + 1, memory_order_release)`, while `ChaseLevDeque::pop()` decremented `bottom_` with `memory_order_relaxed`. Under C++20/RC11 (`P0982R1`, Lahav et al. PLDI 2017), a same-thread `relaxed` store breaks the release sequence, allowing a concurrent `steal()` `bottom_.load(acquire)` to fail to synchronize-with `push()`, read `0` from `buffer_[0]`, and win `CAS(top_)`. Upgrading `pop()`'s store in `core/chase_lev_deque.h` (and `verify/genmc_chase_lev.cpp`) to `std::memory_order_release` eliminated the counterexample across all RC11 executions.

**ARM64 Weak-Memory Soak Breakdown (Run `52257540737`, post-fix `a18c465f`):**

| Stage | ARM `Neoverse-N2` `Release-O3` (`30s`) | ARM `Neoverse-N2` `TSan` (`15s`) |
| :--- | :--- | :--- |
| `Seqlock<Payload64>` (1W-3R) | 740.6M writes (`24.69 M/s`), 177.5M reads (0 torn) | 7.61M writes, 12.94M reads (0 races) |
| `SpscRing<TelemetrySample>` (1P-1C) | 289.7M msgs (`9.64 M/s`, 0 corrupt) | 16.38M msgs (0 races) |
| `ReorderBuffer<64>` (3P-1C) | 113 waves / 462,848 commits (0 out-of-order) | 37 waves / 151,552 commits (0 races) |
| `WorkStealingRuntime` (2P-4W) | 4,374 waves / 17.92M tasks, 7.10M steals, **`premature_wait_idle=0`** | 1,214 waves / 4.97M tasks, 1.05M steals, **`premature_wait_idle=0`** |

> [!TIP]
> **Real bug caught & fixed by the ARM64 soak:** Run [`52256476003`](https://github.com/Fabulous-Samurai/octulip/actions/runs/52256476003) exposed premature quiescence in `WorkStealingRuntime::wait_idle()` (`790/5,065` waves on Neoverse-V3 `Release-O3`, `279/1,277` on Neoverse-N2 `TSan`, `2/4,433` on x86-64). Adding an `in_flight_` counter (`submit()` `fetch_add(relaxed)` → `execute_task()` RAII `fetch_sub(release)` → `wait_idle()` `load(acquire) == 0`) plus `seq_cst` fence and atomic `Cell` fields in `ChaseLevDeque::steal()` (`a18c465f`) reduced `premature_wait_idle` to **`0`** across both ARM64 configurations.

### Cross-Platform Sanitizer Matrix (`TieredMemory` + `ShmIpc` + `FlightTelemetry`)

Global `operator new` / `operator delete` 0-alloc test hooks are guarded with `#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)` so the exact same repository test files run under strict sanitizers on Linux and with active 0-alloc assertions on Windows:

| Environment / Run | `TieredMemory` | `ShmIpc` | `FlightTelemetry` | `exitCode` | Result |
| :--- | :---: | :---: | :---: | :---: | :---: |
| Windows (`ctest`, sanitizers off, 0-alloc active) | 28/28 PASS | 5/5 PASS | 7/7 PASS | 0 | ✅ clean |
| WSL2 Debian Clang 19.1.7 `ASan+UBSan` (strict, no flags) | 28/28 PASS | 5/5 PASS | 7/7 PASS | 0 | ✅ 0 errors / 0 UB |
| WSL2 Debian Clang 19.1.7 `TSan` (`-fsanitize=thread`) | 28/28 PASS | 5/5 PASS | 7/7 PASS | 0 | ✅ 0 data races |

### TLA+ / TLC2 Model Checking (`specs/` — automated in `ci.yml`)

| Model | Verified Contract | States / Distinct / Depth | Result |
| :--- | :--- | ---: | :---: |
| `OctulipSupervisor` | `PhaseValid`, `ReaderFreezesBank`, `Backpressure` | 6,049 / 1,764 / d=33 | ✅ clean (`exit 0`) |
| `OctulipProtocol` | `InOrderDelivery`, `DeliveryIsPrefix`, `WindowBound` | 2,355 / 853 / d=11 | ✅ clean (`exit 0`) |
| `FractalPingPong` | `Capacity`, `NoOverRead`, `InactiveClean` | 152,800 / 29,791 / d=30 | ✅ clean (`exit 0`) |
| `AtomicOrbitModel` | `UniquePetalOwnership`, `NoBlindIsolation` | 4,321 / 900 / d=13 | ✅ clean (`exit 0`) |
| `HannibalBarca` | `Isolation` + `EventuallyHeals` (liveness) | 45 / 12 / d=5 | ✅ clean (`exit 0`) |
| `ChaseLevDeque` (post-fix) | `UniqueHandover` | 1,597 / 928 / d=7 | ✅ clean (`exit 0`) |
| `ChaseLevBuggy` (negative control) | `UniqueHandover` VIOLATED | 25 / 13 / d=5 | ❌ caught (`exit 12`, CI `52258684740`) |

### Lean 4 Machine-Checked Core Proofs (`verify/lean4/` — Lean `v4.37.1`, `0 sorry`)

Pure Lean 4 stdlib proofs (zero external dependencies, zero `sorry` / `axiom` / `admit`), built with `lake build` (automated in `.github/workflows/ci.yml`):

| Module | Theorems | Verified Core Property |
| :--- | ---: | :--- |
| `OctulipCore/Topology.lean` | 6 | $Q_3$ octahedral symmetry, irreflexivity, 3-regularity, XOR isomorphism, diameter $\le 3$, $\le 9$ CAS probes |
| `OctulipCore/Supervisor.lean` | 14 | Pointer-owned commit safety, no concurrent write/read, constructive counterexample for pool-only commit |
| `OctulipCore/TieredMemory.lean` | 3 | `PagedBumpArena` conservation + shield reset safety, `FrozenArena` `kReclaimingBit` zero-UAF invariant |
| `OctulipCore/ReorderBuffer.lean` | 12 | Post-CAS stale rejection, stale-slot eviction (no livelock), gap-free in-order prefix preservation |
| `OctulipCore/SpscTheorem.lean` | 3 | Theorem 3.3 `spsc_zero_drop`, exact conservation (`persisted + dropped = prod`), `K=64 / K_min=32` |
| `OctulipCore/ChaseLev.lean` | 5 | `push`/`steal` invariants, fixed last-element `pop()` win/lose CAS (`UniqueHandover`), buggy phantom-slot counterexample |
| `OctulipCore/Seqlock.lean` | 4 | Even/odd version monotonicity, odd rejection, zero torn reads across all 7 words (56B `OctulipTelemetrySnapshot`) |
| `OctulipCore/HardenedCodec.lean` | 5 | Per-block counter injectivity, `128→64` XOR fold sensitivity (closes `byte 40` blind spot), `flags |= 0x01u` preservation |
| `OctulipCore/ShmIpc.lean` | 16 | `ShmHeader` `layoutHash` & `ready` validation, slot offset bounds, SPSC ring occupancy invariants |
| **Open-Core Total** | **68** | **All 9 open-core modules verified (`0` errors, `0` warnings, `0` `sorry`/`admit`/`axiom`)** |

> [!NOTE]
> **Private / Commercial Boundary:** Outside the public open-core proof set, a separate `LicenseV2.lean` module (`20` theorems, `0 sorry`/`admit`) verifies token parsing invariants in the private/commercial monorepo and is excluded from public `octulip-core`.

### Industrial Validation Suite (`tests/test_octulip_industrial_suite.cpp`)

1. `ZeroHeapAllocationOnHotPath`: Global `operator new` hook proves **0 heap allocations** on the hot execution and telemetry path.
2. `DuckDBBackpressureExactAccounting`: `persisted + dropped == sent` under 10× ring saturation (zero silent drops).
3. `SymphonyMmapBitExactEquivalenceAndCorruptionGuard`: Bit-exact tensor loading (`max_diff == 0.0f`) between RAM and `mmap` + corrupt header rejection.
4. `RecurrentStateLivenessAndResetDeterminism`: Exact `reset_state()` reproducibility across recurrent state transitions.

---

## Quick Start — Zero-Dependency Open-Core (`FetchContent` / `vcpkg`)

The open-core kernel (`Octulip::octulip_core`) isolates optional dependencies cleanly so downstream C++26 projects require **zero** external dependencies (`DuckDB`, `SQLite3`, `Highway`, and `GTest` are not needed when `OCTULIP_HEADER_ONLY=ON` or consumed via `FetchContent` / `vcpkg`):

```cmake
include(FetchContent)
FetchContent_Declare(
  octulip_core
  GIT_REPOSITORY https://github.com/Fabulous-Samurai/octulip-core.git
  GIT_TAG        v2.6.0 # SLSA provenance attached to GitHub Release
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(octulip_core)

target_link_libraries(my_app PRIVATE Octulip::octulip_core)
```

A standalone `vcpkg` port overlay (`2.6.0`) is included at [`packaging/vcpkg/ports/octulip-core/`](packaging/vcpkg/ports/octulip-core/) (`packaging/vcpkg/versions/o-/octulip-core.json`, `AGPL-3.0-only`), and an isolated consumer test lives at [`tests/consumer_fetchcontent_smoke/`](tests/consumer_fetchcontent_smoke/).

## Quick Start (C++ — `CoreRuntimeEngine` + C-API)

```cpp
#include "octulip_c_api.h"
#include <atomic>

void my_task(void* arg, uint32_t worker_id) {
    (void)worker_id;
    static_cast<std::atomic<int>*>(arg)->fetch_add(1, std::memory_order_relaxed);
}

int main() {
    OctulipCoreEngineConfig cfg{};
    cfg.initial_slab_banks_per_pool = 16;
    cfg.enable_crash_protection     = 1;
    cfg.enable_rt_guard             = 1;
    cfg.boost_worker_priority       = 1;
    cfg.idle_policy                 = 1; // Adaptive
    cfg.duckdb_path                 = ":memory:";
    cfg.duckdb_threads              = 1;

    OctulipCoreEngineHandle engine = octulip_core_engine_create(&cfg);
    std::atomic<int> counter{0};
    for (int i = 0; i < 10000; ++i)
        octulip_core_engine_submit(engine, my_task, &counter, UINT32_MAX);

    octulip_core_engine_wait_idle(engine, 5'000'000'000ULL);
    octulip_core_engine_record_epoch(engine, 0.85f, 0);

    OctulipTelemetrySummary sum{};
    octulip_core_engine_get_summary(engine, 100, &sum);
    octulip_core_engine_destroy(engine);
    return 0;
}
```

> [!NOTE]
> Public `octulip-core` (`AGPL-3.0-only`) builds with `OCTULIP_ENABLE_LICENSING=OFF` by default and requires no license key.

---

## Reproducibility (Single-Command Artifact Evaluation, Build & Formal Proofs)

### Single-Command Artifact Evaluation (`Lean 4` + `TLC2` + `GenMC RC11` + `MuJoCo 4.1.0`)

```powershell
# Windows 11 full 4-stage sequential evaluation (WSL2 Lean 4 -> JDK TLC2 -> WSL2 GenMC -> MuJoCo headless; 0 skips):
powershell -ExecutionPolicy Bypass -File .\verify\artifact_eval.ps1
```

```bash
# Linux / WSL2 bash entrypoint (pass --strict to require local Java/TLC2 & MuJoCo headless binary):
bash ./verify/artifact_eval.sh
bash ./verify/artifact_eval.sh --strict
```

### Manual Build, Benchmarks & Formal Proofs

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# Full test suite (`WCET` runs with `RUN_SERIAL TRUE` for jitter-free timing)
ctest --test-dir build -j4 --output-on-failure

# Individual key targets:
.\build\test_IndustrialSuite.exe      # Zero-alloc, mmap bit-exact & DuckDB backpressure accounting
.\build\test_CoreRuntimeDuckDB.exe    # VirtualLock arena + supervisor + DuckDB + Sentinel + LinUCB
.\build\benchmark_wcet.exe            # WCET harness (RDTSCP+LFENCE + DuckDB push_sample gate)
.\build\octulip_showcase.exe          # Full-stack end-to-end showcase

# Industry sector comparison & HFT LOB (live reproducible C++26 sources):
cmake -B benchmarks/sector_branch/build -S benchmarks/sector_branch -DCMAKE_BUILD_TYPE=Release
cmake --build benchmarks/sector_branch/build -j
.\benchmarks\sector_branch\build\octulip_one_shot_bench.exe
.\benchmarks\sector_branch\build\octulip_hft_lob_bench.exe
# Note: Earlier v2.0.x/v2.3.0 tables for octulip_mujoco_bench and octulip_sparse_lob_bench are
# historical archived snapshots; live MuJoCo 4.1.0 reproducibility is provided by:
#   octulip_mujoco_race_server --headless (below).

# Formal verification (TLC2 — run from specs/):
cd specs
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config AtomicOrbitModel.cfg AtomicOrbitModel.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config ChaseLev.cfg ChaseLevDeque.tla
cd ..

# Machine-checked Lean 4 core proofs (v4.37.1 — run from verify/lean4/):
cd verify/lean4
lake build
cd ../..

# Install layout smoke check (headers compile cleanly):
cmake --install build --prefix ./_install_check

# Bare-metal Linux PREEMPT_RT + rtla + perf c2c (--double-cl) harness:
bash ./benchmarks/preempt_rt/run_preempt_rt_suite.sh --dry-run

# Cross-platform pure C++26 MuJoCo 4.1.0 3-stack headless benchmark (SLALOM=0, DELIVERY=1, STORM=2, SPIRAL=3):
.\benchmarks\sector_branch\build\octulip_mujoco_race_server.exe --headless --steps=10000 --scenario=0 --csv=slalom.csv
.\benchmarks\sector_branch\build\octulip_mujoco_race_server.exe --headless --steps=10000 --scenario=2 --csv=storm.csv

# ARM64 / weak-memory soak suite (also runs via .github/workflows/arm64-soak.yml):
cmake --build build --target soak_arm64_weak_memory --parallel
./build/soak_arm64_weak_memory --seconds=30
```

---

## Known Limitations / Threats to Validity

* **x86-64 TSO vs. ARM64 & `PREEMPT_RT`:** Weak-memory correctness is now hardware-validated in GitHub Actions on `ubuntu-24.04-arm` (ARM Neoverse-V3 / Neoverse-N2, `Release-O3` + `TSan` soak via `.github/workflows/arm64-soak.yml`, plus native `FlightTelemetry ON/OFF` test matrices in `ci.yml`). Bare-metal `PREEMPT_RT` Linux and non-virtualized ARM64 multi-socket/long-run tail-latency measurements remain future hardware targets.
* **WSL2 + TSan vs. Bare-Metal:** Sanitizer validation runs under WSL2 Debian (Clang 19.1.7, `ASan+UBSan`/`TSan`), while latency figures come from Windows bare-metal runs. WSL2 virtualization and scheduling can mask or shift timing-sensitive races, so sanitizer cleanliness is not a substitute for bare-metal Linux/ARM64 stress testing.
* **Benchmark Scope:** Numbers are single-machine, microbenchmark-scale results (Intel Arrow Lake-U, 1M–200K iterations, synthetic plus MuJoCo workloads) and should not be generalized to other CPUs, OS schedulers, or production tail distributions.

---

## Future Work & Roadmap

* **Bare-Metal `PREEMPT_RT` Linux & Long-Run ARM64:** Non-virtualized multi-socket ARM64 and `PREEMPT_RT` Linux tail-latency characterization via the [`benchmarks/preempt_rt/run_preempt_rt_suite.sh`](benchmarks/preempt_rt/run_preempt_rt_suite.sh) bare-metal harness (`rtla timerlat`/`osnoise` + `perf c2c --double-cl`).
* **Architecture Decisions:** Concurrent-boundary `std::atomic` retention, open-core boundaries, and flight telemetry promotion are documented in [`ADR-0001`](docs/adr/0001-open-core-boundary-and-storage-isolation.md), [`ADR-0002`](docs/adr/0002-retain-std-atomic-and-eliminate-rmw.md), and [`ADR-0003`](docs/adr/0003-public-flight-telemetry-and-observability-interop.md).
* **Security & ABI Hardening:** Ongoing C-ABI and `IGpuInterop` contract hardening.
* **Heterogeneous Accelerator Offload:** Extending Octulip's zero-copy petal handoff and asynchronous ring topology to support accelerator execution pipelines alongside host CPU/SIMD workers.

---

## Version History

* **v2.6.0 — "Public Flight Telemetry, `MCAP`/`Perfetto`, Arrow↔DuckDB 1.5.6 & Clang 20 RTSan":** Promoted `include/flight_telemetry/` (`FlightRecorder`, `CrashDumper`, `TelemetrySample`) and the zero-dependency **Flight-Test Console** (`examples/flight_console/`) with **`MCAP v0` / `Perfetto .pftrace`** exporters (`ADR-0003`); added zero-dep **Arrow C Data Interface ↔ DuckDB 1.5.6** bridge (`include/telemetry/arrow_c_data.hpp`, `ReusableRamPerfStorage`, `38.55 ms` / `2.59 M-rows/s` vs `42.55 ms` / `2.35 M-rows/s`, `1.104×`); added **Clang 20+ RealtimeSanitizer (`RTSan`)** CI gate (`.github/workflows/rtsan.yml`, `OCTULIP_NONBLOCKING` across 7 hot paths + negative `malloc` trap, public run `53196185083` / private `53196162942`); deployed live GitHub Pages showcase ([`fabulous-samurai.github.io/octulip-core`](https://fabulous-samurai.github.io/octulip-core/), `.github/workflows/pages.yml`); published `v2.6.0` Release with **SLSA provenance** and updated `vcpkg` port (`packaging/vcpkg/ports/octulip-core/`, `2.6.0`); recorded Ubuntu 24.04 ROS 2 Jazzy / SHM IPC matrix (`321 ns` vs `iceoryx2 1,252–1,292 ns`, `rmw_zenoh_cpp 24,296 ns`, `rmw_fastrtps_cpp 35,582 ns`, run `53190811844`) and Core-2 pinned HIL results (`CALM` / `CHURN`).
* **v2.5 — "RMW-Free SpscTulipSupervisor, SingleHopRing & GenMC 5/5":** Added `0-CAS` RMW-free `SpscTulipSupervisor` (Windows `p50=21 ns`, `p99.9=38 ns`, `19.87 Mcyc/s` 1T; WSL2 Linux `p50=25 ns`, `p99.9=102 ns`, `17.96 Mcyc/s` 1T; `MultiOwner` Q3 retained at `51 ns` Win / `68 ns` Linux) and `SingleHopRing<T>` 56B inline-turn SPSC (vs `rigtorp::SPSCQueue v1.1`: WSL2 Linux `p50=53 ns` vs `103 ns`, `stream=335.10` vs `282.69 Mops/s`; Windows P→E `10/2` `p50=80 ns` vs `120 ns`); recorded `Seqlock` `1W-2R` tail latency (`p99.99=281 ns` vs `35,711 ns` Win; `314 ns` vs `32,687 ns` WSL2 Linux); expanded `GenMC v0.20.0 -rc11` verification to `5/5` drivers (`spsc_tulip` `42,986` execs, `single_hop` `50` execs); added bare-metal `benchmarks/preempt_rt/run_preempt_rt_suite.sh` harness and `ADR-0002` / `ADR-0003` architecture notes; hardened `SpscTulipSupervisor::initialize_in_arena(std::byte*, size_t)` with `BankPayload` alignment validation.
* **v2.4.0 — "Dual-Repo Open-Core Release, Lean 4 Proofs & Production Black-Box Telemetry":** Split public `octulip-core` and private monorepo with 14/14 green CI jobs (Linux ASan+UBSan/TSan, ARM64 `FlightTelemetry ON/OFF`, TLC2, Lean 4, `install-smoke`, SonarCloud); added 9 pure-stdlib Lean 4 open-core proof modules (**68** theorems, `0 sorry`/`admit`, verified against current `verify/lean4/OctulipCore/`) and cross-process SHM IPC (`include/ipc/`); fixed `HardenedCodec` (2-round CTR + `128→64` XOR fold, `28.96 ns/cell`, 48/48 tamper rejection), `ChaseLevDeque` default heap (`256 KiB/worker`), `WorkStealingRuntime::wait_idle()` ARM64 quiescence, `CMakeLists.txt` install layout (`OCTULIP_ENABLE_NATIVE_ARCH=OFF`), and `octulip_mujoco_race_server` headless `--dump` pipeline; upgraded `FlightTelemetry` with an overwrite black-box ring buffer, direct `CrashDumper` signal-safe dump + `fsync`/`FlushFileBuffers`, and calibrated `tsc_freq_hz` header timestamps.
* **v2.4 — "Offline Flight Dump Reader & Integrity Suite":** Added standalone `octulip_flight_dump_reader` CLI (`CSV` / 5-table `DuckDB` / `ZSTD Parquet`) with deterministic integrity tests (`normal`, `truncated tail`, `bit-flip`, `bad header`) and `cargo_state` single-source-of-truth `ASOF LEFT JOIN` verification.
* **v2.3.0+ — "Flight Telemetry, Sparse LOB A/B & Cross-Platform Sanitizers":** Added optional `octulip-ext-flight-telemetry` (`OFF` default, crash-safe `FlightRecorder` + POSIX `CrashDumper`); isolated `octulip_sparse_lob_bench.cpp` (`Bitmap2L` 4.00× throughput, 5.98× lower `p99.9` on sparse books) and full-stack `OctulipLobT<bool>` A/B decision gate (`Linear` kept default for dense); set `WCET` to `RUN_SERIAL TRUE` in CTest; guarded global `operator new/delete` test hooks (`+4` lines across 2 test files) and verified 0 errors / 0 UB / 0 data races under strict WSL2 Debian Clang 19.1.7 `ASan+UBSan` and `TSan`.
* **v2.0.x — "Sector Validation, Real MuJoCo 4.1.0 & Formal Liveness":** Industry head-to-head benchmarks against `mimalloc v3.7.2`, `moodycamel::ConcurrentQueue v1.0.5`, and `spdlog v1.17.0`; real DeepMind MuJoCo 4.1.0 Humanoid closed-loop integration (181.7 ns p99, 2.89× fewer >5 µs misses); isolated P-core Intel VTune TMAM validation (7.0× lower L3 Bound); `PetalSlabView<T>` zero-fragmentation packing (99.61% utilization); TLA+ Safety + Liveness verification (`AtomicOrbitModel.tla` / `HannibalBarca.tla`, 0 errors); and `GetSystemCpuSetInformation` hybrid P/E/LPE topology discovery.
* **v1.9.x — "Core Runtime & Zero-Stall DuckDB":** `CoreRuntimeEngine` (`VirtualLock` `PinnedMemoryArena` + arena-backed `OctahedralMemorySupervisor` + `SentinelTCell` + C-API export), zero-stall `DuckDBTelemetryBridge` (31.3 ns p50), `test_octulip_industrial_suite`, and early zero-copy `.symphony` mmap prototyping.
* **v1.9.0 — "The Proof Sprint":** RT Guard (`clock-ovh` + JSON fingerprint), built-in `LinUcbBandit`, `wait_idle` contract, `CellularAllocator` double heap-overflow fix, WCET harness r6.3, TLA+ dual-model Chase-Lev proof.
* **v1.8.0 — "The Determinism Sprint":** Cycle-based WCET gates, lock-free MPMC inbox, `IdlePolicy`, topology-aware runtime (`AUTO` / `SEQUENTIAL` / `CUSTOM`), real zero-copy ECS dispatch.

---

## Technical Reports & Related Research

* E. Sevil, *Octulip Core Technical Report (v2)*, Dept. of Computer Engineering, Eskişehir Osmangazi University (ESOGÜ CENG), 2026 (archived local PDF).
* E. Sevil, *"Octulip Addendum: Cross-Platform Sanitizer Guard Cleanup and ASan / UBSan / TSan Verification Report"*, Technical Report (TR/EN), Dept. of Computer Engineering, Eskişehir Osmangazi University (ESOGÜ CENG), 2026.
* E. Sevil, *"Octulip Addendum: Sparse LOB 2-Level Bitmap Benchmark, Full-Stack A/B Test, and CTest Decision Report"*, Technical Report (TR/EN), Dept. of Computer Engineering, ESOGÜ CENG, 2026.
* E. Sevil, *"Octulip: Tail-Latency Benchmarking Against Industry Standards, Real MuJoCo 4.1.0 Closed-Loop Simulation Evaluation, and TLA+ Liveness Verification"*, Technical Report, Dept. of Computer Engineering, ESOGÜ CENG, 2026.
* E. Sevil, *"Microarchitectural Optimization of Generalized Markov Algorithms on Hybrid x86-64 Architectures"*, Systems & Microarchitecture Study (Intel Arrow Lake-U, AVX2, VTune TMAM), Dept. of Computer Engineering, ESOGÜ CENG, 2026.

**Academic References:** Mike Acton (Data-Oriented Design), Martin Thompson (LMAX Mechanical Sympathy), Sander Mertens (Flecs ECS), Chase & Lev (2005), D. Vyukov (bounded MPMC, 2011), Leslie Lamport (TLA+), Kurt Jensen (Colored Petri Nets), Dao et al. (Mamba), Peng et al. (RWKV-7), Li et al. (LinUCB, 2010).
