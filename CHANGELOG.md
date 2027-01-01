# Changelog

All notable changes to **Octulip** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## Verification Gate & Git Standard

- **Single-focus tasks:** Each task/PR/commit group targets one architectural change.
- **Hot-path release gate:** No version tag is created without a **Clang 23.1.5 `-S` assembly diff** (`.s`: `insns` / `callq` / `branch`) and a passing **Differential Check** (`exitCode=0`).
- **Commit format:** `feat/perf/fix/docs(scope): description [vX.Y.Z]`
- **Single Source of Truth:** `include/version.hpp` and `CMakeLists.txt` `project(Octulip VERSION ...)` must stay synchronized.

---

## [Unreleased]

### Planned
- **Sparse LOB Variant:** Re-evaluate 2-level 64-bit bitmap (`tzcntq`/`lzcntq`) price-level skipping under a dedicated sparse price-distribution benchmark.
- **v2.4.0 / Cross-Platform:** Linux (`PREEMPT_RT`), `TSan`/`ASan`/`UBSan` stress matrices, security/licensing hardening (Ed25519 v2 + optional TPM 2.0 node-locking), and `IGpuInterop` C-ABI contract.

---

## [2.6.0] - 2027-01-01

### Added
- **Public Flight Telemetry & Interop (`ADR-0003`):**
  - Promoted `include/flight_telemetry/` (`TelemetrySample`, `FlightRecorder`, `CrashDumper`) and `examples/flight_console/` (`flight_dump_reader.cpp`, `foxglove-layout.json`) to public `octulip-core` with thin compatibility forwarding headers in `extensions/flight_telemetry/`.
  - Added zero-dependency **MCAP v0** (`--out-mcap`, IEEE CRC32 + `foxglove.PosesInFrame`) and **Perfetto `.pftrace`** (`--out-pftrace`, minimal protobuf `TrackDescriptor`/`TrackEvent`/counter tracks) writers in `include/flight_telemetry/octulip/ext/trace_exporters.hpp`.
- **Zero-Dependency Aerospace Flight-Test Console (`examples/flight_console/`):**
  - Single C++26 localhost HTTP/WebSocket server (`octulip_flight_console`) with symmetric zero-strawman Octulip vs. Ghost Baseline HIL physics, alternating tick execution order, Core 2 non-zero P-core pinning (`--hil-core`), isolated `--crash-worker` (`SIGSEGV`/VEH → FNV-1a64 `CrashDumper`), and 4/4 artifact downloads.
  - Five-system C2/HMI web UI (`index.html`, `styles.css`, `app.js`, `oscilloscope.js`, `quadrotor_view.js`, `DESIGN.md`) using strict `var(--status-*)` tokens, Astro UXDS inline SVG status shapes, unambiguous `% FREE` / `% used` Deadline Budget bar, and zero dummy/fallback data.
- **Zero-Dependency Arrow C Data Interface & DuckDB 1.5.6 Bridge (`include/telemetry/arrow_c_data.hpp`):**
  - Standard `ARROW_C_DATA_INTERFACE` (`ArrowSchema`, `ArrowArray`), RAII lifetime wrappers, and SoA exporters for `storage::TelemetrySample` (`64B`, 11 cols), `OctulipTelemetrySnapshot` (`56B`, 8 cols), and `flight::TelemetrySample` + `FlightPosePayload` (`64B`, 11 cols).
  - Pre-allocated `ReusableRamPerfStorage` pool integrated into `DuckDBTelemetryBridge` (`use_arrow_batch = true`), achieving `38.55 ms` (`2.59 M-rows/s`, **`1.104×`** vs. row-by-row appender at `42.55 ms` / `2.35 M-rows/s`) over 100k rows with zero per-chunk heap allocations and `0 ns` Hot-Plane impact.
- **CI/CD & Packaging (`v2.6.0`):**
  - Extended `.github/workflows/ros2-stackc-bench.yml` to benchmark `RMW_IMPLEMENTATION=rmw_zenoh_cpp` alongside `iceoryx2` and default ROS 2 Jazzy DDS when available.
  - Synchronized `include/version.hpp`, `CMakeLists.txt`, `packaging/vcpkg/ports/octulip-core/vcpkg.json`, and `packaging/vcpkg/versions/baseline.json` to **`2.6.0`**.

### Changed
- **Hot-Path Microarchitectural Optimizations:**
  - `ChaseLevDeque::push()` (`core/chase_lev_deque.h`, mirrored in `verify/genmc_chase_lev.cpp`): owner-local `cached_top_` eliminates redundant cross-core `top_.load(acquire)` MESI traffic during active stealing.
  - `ReorderBuffer` (`protocol/reorder_buffer.hpp`): added `load(relaxed)` TTAS pre-checks before CAS in `receive_packet()` / `commit_next()` and upgraded `wipe_slot()` from 64×1B to 8×8B `volatile uint64_t` stores.
  - `SpscTulipSupervisor` (`supervisor/spsc_tulip_supervisor.hpp`): removed duplicate `header.status` write after `clear()` and added `[[unlikely]]` on error branches.
  - `SingleHopRing` (`include/telemetry/single_hop_ring.hpp`): hoisted `Slot* const data_` onto the immutable header cache line and marked empty/full checks `[[unlikely]]`.
- **Verified Linux ROS 2 Jazzy IPC Matrix (`run 53190811844`):** Octulip SHM ZeroCopy `321 ns` p50 (`0` allocs) vs. `iceoryx2 v0.11.0` `1,252–1,292 ns`, `Serialized MutexCopy` `1,863–1,902 ns`, `rmw_zenoh_cpp` `24,296 ns`, `rmw_fastrtps_cpp` `35,582 ns`.

### Fixed
- Resolved SonarCloud `CRITICAL` findings (`cpp:S5008` `SpscTulipSupervisor::initialize_in_arena(std::byte*, size_t)` and `cpp:S1186` empty no-op comment in `tla_trace.hpp`).
- Bumped `SonarSource/sonarqube-scan-action` from `@v5` to `@v6` in `.github/workflows/ci.yml` (Dependabot High Alert #1).
- Fixed relative include path in `include/telemetry/arrow_c_data.hpp` (`../flight_telemetry/octulip/ext/telemetry_sample.hpp`) so targets without `-Iinclude/flight_telemetry` compile cleanly.

---

## [2.4.2] - 2026-12-30

### Added
- **Open-Core Kernel Separation & Consumer Packaging:**
  - Separated experimental `ai/`, `colony/`, and `gpu/` modules from `octulip-core` behind the `OCTULIP_ENABLE_EXPERIMENTAL` CMake/header seam while preserving all public interfaces in `octulip`.
  - Added zero-dependency `OCTULIP_HEADER_ONLY` (`Octulip::octulip_core`) mode for `FetchContent` and local `vcpkg` port (`packaging/vcpkg/ports/octulip-core/`), plus `tests/consumer_fetchcontent_smoke/`.
- **Reproducible Artifact Evaluation Package (`verify/artifact_eval.sh`, `verify/artifact_eval.ps1`):**
  - Single-command evaluation running Lean 4 (`0 sorry`), TLC2 (`6` positive + `1` negative control), GenMC RC11, and MuJoCo 4.1.0 headless benchmarks.
- **Robotics IPC Pipeline (`extensions/ros2_ipc/`, private monorepo):**
  - End-to-end `MuJoCo -> ShmSeqlockChannel -> LoanedPublisherSink -> PriorityCallbackQueue` pipeline, `ShmZeroCopyLoopbackSink`, optional `RclcppLoanedSink` / `Iceoryx2LoanedSink`, and comparative IPC benchmark.
- **Ed25519 v2 Signed Licensing (`security/ed25519_v2.hpp`, `security/license_manager.hpp`, private):**
  - Self-contained RFC 8032 Ed25519 + SHA-512 + unpadded base64url `OCTU2.<payload>.<sig>` token verification replacing legacy 20-bit checksums, with strict `OCTULIP_ENABLE_TEST_LICENSE` test-key gating and zero private seeds in repository sources.
- **Private CI & Offline Inspection:**
  - Added `.github/workflows/private-extensions.yml` (`extensions/flight_telemetry` read-only, `extensions/ros2_ipc`, Ed25519 v2 test/release contracts) and `tools/sonar-private.properties` for offline `sonar-scanner.bat` simulation dumps without touching public `sonar-project.properties`.

### Changed
- Synchronized version Single Source of Truth (`include/version.hpp`, `CMakeLists.txt`, `packaging/vcpkg/ports/octulip-core/vcpkg.json`) to **`2.4.2`**.
- Aligned `paper/main.typ` and `README.md` with GenMC `v0.20.0` RC11 (`ChaseLevDeque::pop()` `P0982R1` catch) and SonarCloud `95.5%` line coverage / `Quality Gate: OK`.

---

## [2.3.0] - 2026-12-20

### Added
- **Optional Flight Telemetry Extension (`extensions/flight_telemetry/`, default `OFF`):**
  - Header-only `INTERFACE` target `octulip_ext_flight_telemetry` with alias `Octulip::FlightTelemetry`.
  - `include/octulip/ext/telemetry_sample.hpp`: Cache-line-aligned 64B POD `TelemetrySample` (`static_assert` for `alignas(64)`, `sizeof == 64`, `std::is_standard_layout_v`, `std::is_trivially_copyable_v`) with `rdtscp`, `sequence_id`, `epoch_id`, `mission_id`, `channel_id`, `flags` (`SampleFlags`), `reserved`, and `payload[32]`.
  - `include/octulip/ext/flight_recorder.hpp`: Lock-free `FixedSpscRing` (0 alloc / 0 syscall hot path), `drain_to_cold()` into `ColdArena`/`PagedBumpArena` with atomic 85% `BufferShieldArena` activation and exact `persisted + dropped == sent` accounting, plus `seal_snapshot()` / `acquire_frozen_view()` (`PAGE_READONLY` / `PROT_READ`) and `mark_mission_done()` / `reclaim_frozen()`.
  - `include/octulip/ext/crash_dumper.hpp`: Signal-safe `CrashDumper` flushing trailing `max_bytes` via pre-opened native handles (`CreateFileA`/`WriteFile` on Windows, `open`/`write` on POSIX) with zero heap allocation and no locks.
  - `tests/test_flight_telemetry.cpp`: 5 GTest cases covering POD layout, 0 hot alloc, 85% Shield + exact accounting, `PAGE_READONLY` snapshot, and crash-dump write/readback.

### Changed
- Synchronized version Single Source of Truth (`include/version.hpp` and `CMakeLists.txt`) to **`2.3.0`**.
- Added `option(OCTULIP_EXT_FLIGHT_TELEMETRY ... OFF)` and `cmake_dependent_option(OCTULIP_EXT_FLIGHT_TELEMETRY_TESTS ... OFF)` to root `CMakeLists.txt` with zero changes to `octulip-core`.

### Verified
- `OCTULIP_EXT_FLIGHT_TELEMETRY=OFF`: **42/42 PASS** (`10.28s`, `exitCode=0`).
- `OCTULIP_EXT_FLIGHT_TELEMETRY=ON`: `FlightTelemetry` (**5/5 GTest PASS**, `0.02s`, `0` warnings); transient `WCET #30` jitter (`AI Bandit choose p99=368.6/200 ns`) during parallel `ctest` passed standalone (`0.96s`, `exitCode=0`).

---

## [2.3.0] - 2026-12-20

### Added
- **Optional Black-Box Flight Telemetry Extension (`extensions/flight_telemetry/`, default `OFF`):**
  - CMake isolation via `option(OCTULIP_EXT_FLIGHT_TELEMETRY ... OFF)` and `cmake_dependent_option(OCTULIP_EXT_FLIGHT_TELEMETRY_TESTS ...)` with `Octulip::FlightTelemetry` `ALIAS` target.
  - **`telemetry_sample.hpp`:** 64B cache-line aligned POD `TelemetrySample` (`static_assert` for `alignof == 64`, `sizeof == 64`, standard-layout, trivially copyable).
  - **`flight_recorder.hpp`:** Lock-free `FixedSpscRing` hot-path `record()` (`0` heap alloc, `0` syscall) draining into `ColdArena` / `BufferShieldArena` (85% HWM) and sealing immutable `FrozenArena` (`PAGE_READONLY` / `PROT_READ`) `const FrozenView*` snapshots.
  - **`crash_dumper.hpp`:** Signal-safe `CrashDumper` using pre-opened native handles (`WriteFile` on Windows, `write` on POSIX) with zero heap allocations.
  - **Tests (`tests/test_flight_telemetry.cpp`):** 5/5 GTest cases verifying POD layout, zero hot-path allocs, burst shield + exact loss accounting, `PAGE_READONLY` snapshots, and crash dump write/read-back.

### Changed
- Synchronized version Single Source of Truth (`include/version.hpp` and `CMakeLists.txt`) to **`2.3.0`**.

### Verified
- `OCTULIP_EXT_FLIGHT_TELEMETRY=OFF`: **42/42 PASS** (`exitCode=0`).
- `OCTULIP_EXT_FLIGHT_TELEMETRY=ON`: **`FlightTelemetry` (#43) 5/5 PASS**, `WCET` (#30) **PASS** on re-run (`exitCode=0`).

---

## [2.2.0] - 2026-12-20

### Added
- **`include/octulip/tiered_memory.hpp` (C++26, header-only, zero ABI break):**
  - **`TierTag` + `constexpr` Policy Table (`kTierPolicies`):** `O(1)` compile-time lookup (`ComputeIntermediate`, `TelemetryFrame`, `StaticAsset`, `HotScratch`) with `estimated_work_ns` thresholds and zero heap/dynamic branching tree.
  - **`ColdArena` (`PagedBumpArena`):** Fixed-capacity paged chunks grouped by `mission_id` for `O(1)` bulk `reclaim_mission()`.
  - **Pre-Reserved `BufferShieldArena`:** Compile-time bounded at 35%–55% (default 50%) of main arena capacity; activated atomically at **85%** high-watermark with zero `malloc`/`mmap`/`VirtualAlloc` on the hot path. Exact loss accounting (`persisted + dropped == sent`).
  - **`FrozenArena` & `const FrozenView*`:** OS page protection via `VirtualProtect` (Windows `PAGE_READONLY`) / `mprotect` (POSIX `PROT_READ`), atomic immutable publish (`release`/`acquire`), no single-object delete, and `O(1)` bulk reclaim via `mark_mission_done()` + `reclaim_completed()` when `readers == 0`.
  - **Lifetime Policies:** `PipelineScoped` (with RAII `FrozenEpochGuard`) and `ResidentPinned` (kept pinned across `mission_done` until explicit `unpin()`).
  - **CPN Transition Guards (`cpn_guard`):** `can_hot_to_cold`, `can_cold_to_shield`, `can_seal_to_frozen`, and `can_reclaim_frozen`.
- **Unit Tests (`tests/test_tiered_memory.cpp`, CTest `TieredMemory`):** Verifies constexpr policy & CPN guards, mission grouping/bulk reclaim, 85% shield activation with `0` heap allocs (global `operator new` hook), exact loss accounting, `VirtualQuery` `PAGE_READONLY` lock, and `PipelineScoped` vs `ResidentPinned` lifetime separation.

### Changed
- Synchronized version Single Source of Truth (`include/version.hpp` and `CMakeLists.txt`) to **`2.2.0`**.

### Verified
- `ctest --test-dir build -R "^TieredMemory$" --output-on-failure`: **5/5 GTest cases PASS** (`0.02s`, `exitCode=0`).
- Full existing test suite check executed against `build/`.

---

## [2.1.0] - 2026-12-19

### Added
- **Version Single Source of Truth:** `include/version.hpp` (`OCTULIP_VERSION_MAJOR=2`, `MINOR=1`, `PATCH=0`, `STRING="2.1.0"`) synchronized with `CMakeLists.txt`.
- **HFT LOB Ablation Suite (`benchmarks/sector_branch/octulip_hft_lob_bench.cpp`):**
  - Added `Baseline_mimalloc_SpscRing` (isolates allocator/layout from logging).
  - Added `Baseline_mimalloc_Quill` (`odygrd/quill v14.1.0`, fixed `8 MiB BoundedDropping` queue preallocated before hot loop).
  - Added `StdLib_LOB_O1Cancel` reference STL baseline and differential check (`fills=64757, cancels=36354`).
- **Core Sector Benchmarks:** Added `EnTT v3.16.0`, `Flecs v4.2.0`, and `JoltPhysics v5.6.0` via CMake `FetchContent`.
- **README Positioning:** Added *Design Philosophy: The Brain, Not a Replacement Muscle*, *Non-Goals*, and *Early Access Evaluation* sections.

### Changed
- **Topology-Aware Thread Pinning (Intel Core Ultra 7 255U, P=2 / E=10):**
  - Reserved **Core 0** for Windows IRQ/DPC/DWM interrupts.
  - Moved hot-path pinning from Core 0 to **Core 1** (P-core) and cold/telemetry pinning from Core 13 to **Core 12** (SMT-free E-core).
- **mimalloc Fair Baseline:** Disabled `MI_STATS=OFF` and `MI_PROFILE=OFF` in `benchmarks/sector_branch/CmakeLists.txt`.
- **Custom Keygen:** Updated offline license seed/mixer to Bismuth-209 constants (`security/license_manager.hpp`, local `build/keygen.exe`).

### Performance
- **`ConstexprPool` + `std::span<int32_t, MAX_ORDERS>` (`OctulipLob::free_stack_`):**
  - Eliminated `std::vector` slow-path reallocation bloat from the hot `RDTSCP + LFENCE` loop.
  - **Assembly diff (Clang 23.1.5 `-O3 -march=native -S`):** `insns` **345 -> 268 (-22.3%)**, `callq` **6 -> 0** (`_Znwy`/`memcpy`/`_ZdlPv` completely removed), `branches` **45 -> 35 (-22.2%)**.
  - **HFT LOB (Core 1 hot / Core 12 cold, 200k orders):** `p50` **258.6 ns**, `p99` **431.1 ns**, `p99.9` **497.3 ns**, `p99.99` **6,591.8 ns**, throughput **3.97 M_ord/s**.

### Verified
- **Differential Check:** `PASS` across all 6 HFT LOB stacks (`fills=64757, cancels=36354`, `exitCode=0`).
- **Quill Fixed Queue Run:** **0 dropped events** reported in the v2.1.0 benchmark run.

---

## [2.0.0]

### Added / Performance / Verified
- **Real DeepMind MuJoCo 4.1.0 Closed-Loop Evaluation (`Humanoid`):** **181.7 ns p99** (Nihat Adar validation package), **2.89x** fewer >5 us misses vs. industry baseline.
- **`PetalSlabView<T>`:** Zero-fragmentation fixed-size POD packing achieving **99.61%** memory utilization (64B payloads) at sub-nanosecond amortized overhead.
- **Intel VTune Profiler 2026.2 (`uarch-exploration` / TMAM):** **7.0x** lower P-core L3 Bound contention (`2.1% -> 0.3%`) and **4.82x** lower Bad Speculation (`5.3% -> 1.1%`).
- **TLA+ / TLC2 Formal Liveness Proof:** `AtomicOrbitModel_Full.tla` verified clean across **46,297 states** (`10,800` distinct, depth `26`).

---

## [1.9.x]

### Added / Verified
- **Octahedral TMA Core:** 24 petals (8 pools, 3-regular graph, triple buffering) inside a **2,432 KB** `VirtualLock`/`mlock`-pinned `PinnedMemoryArena`.
- **7-State FSM & `SentinelTCell`:** Fault isolation and healing supervisor contract.
- **DuckDB Zero-Stall Telemetry Bridge:** 64B POD `SpscRing` -> isolated cold-core `duckdb_appender` (`p50 = 31.3 ns`, `p99 = 38.6 ns`).
- **Formal Verification Foundation:** 7 TLA+ models in `specs/` including post-fix `ChaseLevDeque` and counterexample-catching `ChaseLevBuggy`.
