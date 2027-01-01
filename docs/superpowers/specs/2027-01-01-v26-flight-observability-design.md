# Octulip v2.6 — Flight Observability, `MCAP`/`Perfetto` Interop & Aerospace Flight-Test Console Design

- **Date:** 2027-01-01
- **Status:** Draft — Pending Approval
- **Related ADRs:** [`ADR-0001`](../../adr/0001-open-core-boundary-and-storage-isolation.md), [`ADR-0002`](../../adr/0002-retain-std-atomic-and-eliminate-rmw.md), [`ADR-0003`](../../adr/0003-public-flight-telemetry-and-observability-interop.md)
- **Glossary:** [`GLOSSARY.md`](../../../GLOSSARY.md)

---

## 1. Intent & Why

Octulip's C++26 core delivers sub-microsecond deterministic latency (`21–25 ns` RMW-free `SpscTulipSupervisor`, `53 ns` WSL2 Linux `SingleHopRing`, `22.7 ns` 16 KB `PetalSwap`, `350 ns` SHM IPC) backed by formal proofs (Lean 4, TLA+/TLC2, live NDJSON trace validation, and GenMC RC11). However, its current robotics-facing demo (`tools/visualizer-pro/` + `octulip_mujoco_race_server.cpp`) presents three racing drones through gates—a layout that reads like a student/game demo rather than a production-grade real-time systems runtime.

This design brings the user-facing observability surface up to the same engineering bar as the kernel by combining **industry-standard robotics/real-time formats** (`MCAP` for Foxglove/Lichtblick/PlotJuggler and `Perfetto` `.pftrace` for nanosecond scheduling/jitter forensics) with a serious, zero-dependency **Flight-Test Console** running a single MuJoCo 4.1.0 Quadrotor HIL plant, a **Ghost Baseline** deviation overlay, and a **Chaos Switchboard** capable of triggering a real isolated child-process `SIGSEGV` crash and immediate black-box recovery.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Maintain latency & determinism leadership:** Preserve sub-microsecond p50/p99.9 figures across all core microbenchmarks and IPC suites with **zero (`0 ns`) hot-path overhead** added to `FlightRecorder::record()`, `SpscTulipSupervisor`, or `SingleHopRing`.
- **Standard robotics & real-time interoperability:** Export valid `.mcap` (with a ready-to-import `foxglove-layout.json`) and `.pftrace` (`ui.perfetto.dev`) directly from chunked **Flight Dump** files via zero-dependency C++26 writers inside `flight_dump_reader`.
- **Production-grade Flight-Test Console:** Replace the gamified 3-drone race showcase with a self-contained, zero-dependency ES-Module web console served by a single C++26 binary (`examples/flight_console/`), supporting both **Aerospace Dark** (default `#0B0E14`, 1px technical grid, zero neon) and **High-Contrast Light** themes.
- **Honest fault injection & crash forensics:** Drive live Heap Churn, Cold-Plane I/O Saturation, Wind Impulse, and a **real isolated child-process `SIGSEGV` crash** whose `CrashDumper` writes `flight_dump.bin`, verified live via FNV-1a64 checksum and scrubbable pre-crash timeline.
- **Dual audience clarity:** Immediately credible to hardcore robotics/systems engineers (jitter oscilloscope, deadline margins, `.mcap`/`.pftrace` downloads) and academic/grant evaluators (10-second visual comprehension, single-command reproducibility).
- **Public Open-Core availability:** Promote `flight_telemetry`, exporters, and the **Flight-Test Console** into public `octulip-core` per [`ADR-0003`](../../adr/0003-public-flight-telemetry-and-observability-interop.md).

### Non-Goals
- Building a full Foxglove Studio or Perfetto replacement (drag-and-drop dashboard editors, plugin marketplaces, cloud fleet storage).
- Adding a Node.js / npm / Vite / React build step to the C++26 repository.
- Adding artificial sleeps, throttles, or mismatched control periods to the **Ghost Baseline**.
- Expanding `octulip-core` with AI/ML engines, commercial licensing modules, or `extensions/ros2_ipc`.

### Anti-Goals
- Any arcade/game visual cues (glowing neon borders, racing rings, lap counters, cartoonish crash animations).
- Any ABI change to `OctulipTelemetrySnapshot` (`sizeof == 56`, `alignof == 8`) or `TelemetrySample` (`sizeof == 64`, `alignof == 64`).
- Removing `std::atomic` from any concurrent boundary (`ADR-0002`).
- Any private-only file, internal roadmap, or commercial extension leaking into public `octulip-core`.

---

## 3. Non-Negotiable Constraints

- **Language & Allocation:** C++26, zero steady-state heap allocation on the **Hot Plane**, zero runtime dependency on external protobuf/mcap SDKs inside `flight_dump_reader`.
- **Concurrency & ABI:** `std::atomic` retained on all concurrent boundaries; `OctulipTelemetrySnapshot` (`56B`, `alignof == 8`) and `TelemetrySample` (`64B`, `alignof == 64`) untouched.
- **Security Hygiene:** The **Flight-Test Console** HTTP/WebSocket server binds strictly to `127.0.0.1` (`::1`), validates `Origin` against localhost only (preventing CSWSH), validates `Sec-WebSocket-Key`, and enforces strict request-size limits.
- **Build & Verification Hygiene:** CPU-capped builds (`-j 4`, `ctest -j 2`), clean under WSL2 Debian Clang 19.1.7 `ASan+UBSan` & `TSan`, GenMC RC11, CodeQL, and SonarCloud.

---

## 4. Considered Approaches & Selected Decisions

### 4.1 Roadmap Pacing (`v2.6`)
- **Core-First `v2.6` *(Selected)*:** `Faz 0` (Living-docs sync & Sonar cleanup) → `Faz 1` (Public `flight_telemetry` + `MCAP`/`Perfetto` exporters + **Flight-Test Console**) → `Faz 2` (`arrow-nanoarrow` ↔ DuckDB zero-copy bridge) → `Faz 3` (ROS 2 / SHM IPC comparison matrix + `vcpkg` upstream port). Delivers maximum engineering depth and visual proof while keeping the kernel lean.
- **Benchmark-First `v2.6`:** Jump straight to the cross-process IPC comparison matrix before exporters and console. Rejected because it delays fixing the weak public robotics showcase.
- **Light `v2.6` + Early `v2.7`:** Defer `nanoarrow` and IPC matrix to start Rust/HFT work early. Rejected because it fragments `v2.6` robotics/telemetry depth.

### 4.2 Showcase Architecture
- **Hybrid: `MCAP`/Foxglove + `Perfetto` + Serious Flight-Test Console *(Selected)*:** Combines industry-standard offline/live file formats with an immediate 1-command interactive HIL console.
- **Zero Custom UI (Exporters Only):** Lowest maintenance, but loses the instant live **Chaos Switchboard** + `SIGSEGV` crash-recovery demonstration.
- **Custom Console Only:** Strong visual story, but fails interoperability expectations of robotics/real-time engineers who live in Foxglove and Perfetto.

### 4.3 Open-Core Boundary
- **Promote `flight_telemetry` + Exporters + Console to Public `octulip-core` *(Selected — `ADR-0003`)*:** Single source of truth for the 64B **Telemetry Sample** and chunked FNV-1a64 **Flight Dump** format, publicly auditable.
- **Keep `extensions/flight_telemetry` Private:** Rejected due to schema/format duplication.

### 4.4 Frontend Packaging
- **Zero-Dependency ES Modules + Canvas2D *(Selected)*:** Opens instantly from a single C++26 binary with zero npm/Vite build overhead.
- **Vite + React/TypeScript:** Rejected to avoid Node build coupling in a C++26 kernel repo.

### 4.5 Physical Plant & Theme
- **MuJoCo 4.1.0 Precision Quadrotor HIL + **Ghost Baseline** *(Selected)*:** Aligns semantically with aerospace black-box **Flight Dump** forensics while comparing Octulip directly against a non-deterministic baseline on identical disturbances and deadlines.
- **Dual Theme *(Selected)*:** Aerospace Dark (`#0B0E14`, muted slate grid, monospace tabular metrics, semantic status colors only) by default, plus High-Contrast Light toggle for slides/papers/projectors.

---

## 5. Phased Design Specification

### Faz 0 — Living-Docs Sync & SonarCloud Cleanup
1. Synchronize `README.md` with current `v2.5` verified results (`SpscTulipSupervisor`, `SingleHopRing`, `Seqlock`, `5/5` GenMC RC11 drivers, `PREEMPT_RT` harness, updated architecture/reproduction commands).
2. Resolve the two open SonarCloud `CRITICAL` findings in `octulip-core`:
   - `supervisor/spsc_tulip_supervisor.hpp:93` (`cpp:S5008`): Replace raw `void*` arena parameter with a typed pointer/byte-span (`std::byte*` or documented `std::span<std::byte>`) without breaking ABI or call sites (keep inline forwarding overload only if external callers require it).
   - `include/telemetry/tla_trace.hpp:181` (`cpp:S1186`): Add an explicit explaining comment inside the disabled-mode no-op function body.
3. Commit pending `.gitignore` (`graphify-out/`) and `AGENTS.md` updates alongside `README.md` and Sonar fixes, then selectively sync `octulip-core` and confirm CI + SonarCloud green.

### Faz 1 — Public `flight_telemetry`, `MCAP`/`Perfetto` Exporters & Flight-Test Console

#### 1A. Public Promotion (`ADR-0003`)
- Move/expose `telemetry_sample.hpp`, `flight_recorder.hpp`, `crash_dumper.hpp`, `flight_dump_reader.cpp`, and their unit/integrity tests cleanly in `octulip-core` (updating `CMakeLists.txt` and `tools/export_public_core.ps1`).
- Keep `extensions/ros2_ipc` and all private paths strictly excluded. Verify `ZERO_PRIVATE_LEAKS_OK` after export.

#### 1B. Zero-Dependency `MCAP` & `Perfetto` Writers (`flight_dump_reader`)
Extend `flight_dump_reader` with two new CLI flags (preserving existing `--out-csv`, `--out-duckdb`, `--out-parquet`, and exit codes `0..5`):
- **`--out-mcap <path>`:** Writes a valid **MCAP v0** file (magic header/footer, IEEE CRC32 summary/data sections, JSON schema + channels for `/octulip/pose` [`FlightPosePayload`], `/octulip/metrics` [`CoreMetricsPayload`], `/octulip/state` [`FlightStatePayload`], and `/octulip/events` [crash/shield/deadline-miss markers]). Ships a companion `foxglove-layout.json` configured with 3D trajectory, latency time-series, and event log panels for instant import into Foxglove Studio or Lichtblick.
- **`--out-pftrace <path>`:** Writes a valid **Perfetto** `TracePacket` protobuf binary wire-format stream (hand-rolled minimal varint/length-delimited encoder — zero external protobuf dependency) containing:
  - Process/Thread `TrackDescriptor`s (`HotPlane::ControlLoop`, `ColdPlane::Telemetry`),
  - Nanosecond `TrackEvent` slices for control tick durations (derived from calibrated `tsc_freq_hz`),
  - Instant events for `DeadlineMiss`, `ShieldActive`, and `CrashMarker`,
  - Counter tracks for `latency_ns`, `cross_track_cm`, and `buffer_shield_hwm_pct`.

#### 1C. Aerospace **Flight-Test Console** (`examples/flight_console/`)
GUI design, implementation, and visual/accessibility audit MUST invoke the 4-skill frontend stack: **`ui-ux-pro-max`**, **`frontend-design`**, **`design-taste-frontend`** (`taste-skill`), and **`web-design-guidelines`**.

Single C++26 binary (`octulip_flight_console`) serving static ES-Module assets on `http://127.0.0.1:8787` (with localhost-only `Origin` check and WebSocket telemetry framing):
1. **Precision Quadrotor HIL Viewport:** Clean wireframe/shaded CAD-style Quadrotor attitude + trajectory driven by real kinematics (or MuJoCo 4.1.0 when present), overlaid with the semi-transparent **Ghost Baseline** trajectory computed under identical wind/disturbance inputs using a standard non-deterministic `malloc + mutex` worker loop (**no artificial sleeps**).
2. **60fps Latency Oscilloscope (`Canvas2D`):** Live rolling waveform displaying `p50`, `p99`, `p99.9`, `max`, jitter delta, and an explicit horizontal control-period deadline marker (`1.0 ms` / configurable) with `tabular-nums` monospace readouts.
3. **Chaos Switchboard:** Real, toggleable fault injectors:
   - *Heap Churn Storm:* Background allocator contention thread stressing OS heap locks.
   - *Cold-Plane I/O Saturation:* Sustained burst pushing the bounded **Shield** / telemetry ring near capacity.
   - *Physical Disturbance Impulse:* Instantaneous crosswind/step-impulse applied identically to both Octulip and **Ghost Baseline**.
   - *Inject Worker `SIGSEGV` (Real Crash):* Spawns an isolated child worker attached to `FlightRecorder` + `CrashDumper`, triggers a real fatal fault, captures the written `flight_dump.bin`, runs `flight_dump_reader` automatically, and transitions the console into Post-Mortem Forensic Mode without crashing the UI server.
4. **Post-Mortem Black-Box Drawer:** Displays `flight_dump_reader` verification summary (`PASS` / `TRUNCATED` / `CORRUPT`, chunk counts, FNV-1a64 digest badge), interactive pre-crash microsecond timeline scrubber, and one-click downloads for `.mcap`, `foxglove-layout.json`, `.pftrace`, and raw `.bin`.
5. **Dual Theme Toggle:** Defaults to **Aerospace Dark** (`#0B0E14` surface, `#141923` panels, `#232B38` 1px borders, `#E6EDF3` primary ink, `#00B4D8` nominal trace, `#F59E0B` shield/warning, `#EF4444` deadline-miss/crash); instant toggle to **High-Contrast Light** (`#F8FAFC` / `#FFFFFF` / `#CBD5E1` / `#0F172A`).

#### 1D. Faz 1 Verification Gates
- Unit & wire-format tests: MCAP v0 magic bytes, record lengths, chunk CRC32, and schema/channel round-trip; Perfetto protobuf varint/field decoding confirming `TrackDescriptor` + `TrackEvent` + `CrashMarker` integrity.
- Real isolated child-process crash E2E test verifying exit-signal capture, valid FNV-1a64 `flight_dump.bin`, and successful `.mcap`/`.pftrace` export.
- Hot-path zero-regression check: `FlightRecorder::record()` and `SingleHopRing` / `SpscTulipSupervisor` microbenchmarks show zero regression vs. `v2.5` baseline.
- Browser visual QA on both **Aerospace Dark** and **High-Contrast Light** themes at desktop viewport (`1440×900` & `1248×800`).

### Faz 2 — `arrow-nanoarrow` ↔ DuckDB Zero-Copy Cold-Plane Bridge
- Stream fixed `56B` `OctulipTelemetrySnapshot` / `64B` `TelemetrySample` batches from the **Cold Plane** ring into DuckDB via Arrow C Data Interface (`ArrowSchema` / `ArrowArray`), eliminating intermediate row-by-row serialization copies.
- Gate on measured cold-plane CPU/memory reduction with **zero** `Hot Plane` p50/p99.9 regression and exact conservation (`persisted + dropped = sent`).

### Faz 3 — ROS 2 / SHM IPC Leadership Matrix & `vcpkg` Upstream Port
- Reproducible Linux CI benchmark matrix comparing Octulip SHM Zero-Copy against `rmw_iceoryx2`, `rmw_zenoh`, and `Agnocast v3.0.0` under identical payloads and deadlines.
- Prepare a clean `vcpkg` port (`vcpkg.json` + `portfile.cmake` + install smoke test), refresh `README.md`, `CHANGELOG.md`, `GLOSSARY.md`, `graphify-out/`, and Obsidian Memory Center for `v2.6.0`.

---

## 6. Builder-Check Decisions & Remaining Calls

The following concrete defaults were settled after codebase cross-checking against `TelemetrySample` (64B), `OctulipTelemetrySnapshot` (56B), and `tools/export_public_core.ps1`:

- **Real Crash Trigger & Sanitizer Handling:** The isolated child worker executes a real fault path (`sigaction` on POSIX; VEH/`SetUnhandledExceptionFilter` or `raise(SIGSEGV)`-verified `CrashDumper` path on Windows). The crash-capture E2E test runs in an unsanitized build or with `handle_segv=0` so sanitizers do not intercept the child signal before `CrashDumper` flushes.
- **`MCAP` Native 3D Compatibility & Compression:** `--out-mcap` emits **uncompressed MCAP v0** chunks (zero external compression deps, IEEE CRC32 integrity) and includes a `foxglove.PosesInFrame` JSON channel alongside `/octulip/pose`, `/octulip/metrics`, `/octulip/state`, and `/octulip/events` so Foxglove/Lichtblick native 3D panels render immediately.
- **`Perfetto` `.pftrace` Slice Synthesis & Legacy Dumps:** `HotPlane::ControlLoop` `TrackEvent` slices are synthesized as `[max(0, t_ns - latency_ns), t_ns]` from `FlightPosePayload::latency_ns`. `DeadlineMiss` instant events fire whenever `missed_deadlines` increments relative to the prior sample. Legacy `tsc_freq_hz == 0` dumps emit a `stderr` warning and fall back to raw `rdtscp` units.
- **Frozen ABI & Attitude Derivation:** `TelemetrySample` (64B), `FlightPosePayload` (32B), and `OctulipTelemetrySnapshot` (56B, HFT/LOB core snapshot) remain **100% ABI-frozen**. Visual roll/pitch/yaw for the Quadrotor viewport and `foxglove.PosesInFrame` are derived analytically from velocity/acceleration (no schema bump). Legacy `FlightStatePayload` fields remain read-compatible.
- **Public Promotion Paths & Test Fixtures:** Because `tools/export_public_core.ps1` excludes `^extensions(/|$)`, `^tools(/|$)`, and `*.bin`, promoted headers/sources move to canonical public paths (`include/flight_telemetry/` + `examples/flight_console/`, keeping `octulip::ext::flight` namespace compatibility), and tests generate binary `.bin` crash-dump fixtures at runtime.
- **Faz 2 Zero-Dep Arrow Interface & Faz 3 CI Posture:** Faz 2 implements the minimal Arrow C Data Interface (`ArrowSchema`/`ArrowArray`) directly (zero mandatory external deps; opt-in `arrow-nanoarrow` flag) bridging `OctulipTelemetrySnapshot` (56B) and optional `TelemetrySample` (64B). Faz 3 runs the heavy ROS 2 / IPC matrix (`rmw_iceoryx2`, `rmw_zenoh`, `Agnocast v3.0.0`) inside a pinned `workflow_dispatch` Docker job rather than standard PR CI.

## 7. Left to the Builder

- Exact internal wire-encoding helper layout inside `flight_dump_reader` (keep cohesive in 1–2 small files per `nano-coding`).
- Platform-specific child-process launch/reap helpers for the isolated `SIGSEGV` crash demo (`CreateProcess` on Windows, `fork`/`execvp` on POSIX).
- Exact Canvas2D rendering geometry and DPR scaling for the oscilloscope and Quadrotor viewport.
- Dynamic MuJoCo 4.1.0 detection in `examples/flight_console/CMakeLists.txt` with mandatory analytical quadrotor plant fallback when MuJoCo SDK is absent.
- Whether `tests/test_octulip_regression_suite.cpp` and `tests/stress/test_property_and_soak.cpp` remain private or move alongside promoted tests.
