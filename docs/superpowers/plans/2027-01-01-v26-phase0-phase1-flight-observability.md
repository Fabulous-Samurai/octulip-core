# Octulip v2.6 Phase 0–1 (Flight Observability & Flight-Test Console) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver `v2.6` Phase 0 (living-docs `v2.5` sync + SonarCloud `CRITICAL` cleanup) and Phase 1 (public `flight_telemetry` promotion, zero-dependency `--out-mcap` / `--out-pftrace` exporters with `foxglove-layout.json`, and the zero-dependency Aerospace **Flight-Test Console** with real isolated child-process `SIGSEGV` crash recovery and dual theme).

**Architecture:** Promote `flight_telemetry` headers (`telemetry_sample.hpp`, `flight_recorder.hpp`, `crash_dumper.hpp`) to canonical public `include/flight_telemetry/octulip/ext/` with thin compatibility forwards inside `extensions/flight_telemetry/`. Add zero-dependency MCAP v0 (uncompressed + CRC32 + `foxglove.PosesInFrame`) and Perfetto protobuf writers into `examples/flight_console/flight_dump_reader.cpp`. Build a single C++26 localhost server (`examples/flight_console/flight_console_server.cpp`) reusing `include/net/ws_minimal.hpp` to drive a 1 kHz Quadrotor HIL plant vs. honest **Ghost Baseline** over pure ES-Module + Canvas2D UI assets with zero npm/Vite build dependencies.

**Tech Stack:** C++26 (`Clang 19.1.7` WSL2 / `Clang 23.1.5` Windows), CMake 3.31+, Ninja, GoogleTest, RFC 6455 WebSockets (`include/net/ws_minimal.hpp`), MCAP v0 (IEEE CRC32), Perfetto TracePacket protobuf wire format, ES Modules + Canvas2D, `ASan+UBSan`/`TSan`, `graphify`.

**Spec:** [`docs/superpowers/specs/2027-01-01-v26-flight-observability-design.md`](../specs/2027-01-01-v26-flight-observability-design.md)

---

## Global Constraints

- C++26, zero steady-state heap allocation on the **Hot Plane**, zero runtime dependency on external protobuf, mcap, or Node/npm SDKs.
- Retain `std::atomic` on all concurrent boundaries (`ADR-0002`).
- ABI-frozen wire structs: `OctulipTelemetrySnapshot` (`sizeof == 56`, `alignof == 8`), `TelemetrySample` (`sizeof == 64`, `alignof == 64`), `FlightPosePayload` (`sizeof == 32`).
- `octulip_flight_console` binds strictly to `127.0.0.1` (`::1`), validates localhost-only `Origin`/`Host`, validates `Sec-WebSocket-Key`, and enforces request-size limits.
- CPU anti-starvation: cap builds to `-j 4`, run `ctest` with `-j 2` (`-j 1` for heavy/WCET), wrap WSL2 commands in `nice -n 10`, never run Windows and WSL2 builds concurrently.
- Mandatory engineering discipline on every task: `ponytail` + `rtk` + `tokeneconomizer` + `nano-coding`/`nanolize`, and consult `graphify-out/GRAPH_REPORT.md` / `graphify-out/graph.json` before raw grep tours.
- Mandatory 4-skill GUI stack for Task 5: `ui-ux-pro-max`, `frontend-design`, `design-taste-frontend` (`taste-skill`), and `web-design-guidelines`.
- Public boundary cleanliness: zero private manuscript, conference, commercial vertical, or advisor-title leaks in any public file; `extensions/ros2_ipc`, `paper/`, `ai/`, `security/license_manager.hpp`, internal `tools/`, and `*.bin` remain excluded from `octulip-core`.

## Review Focus

1. **Legacy `tsc_freq_hz == 0` or truncated/corrupt tail chunks passed to `--out-mcap` / `--out-pftrace`:** Must print a clear `stderr` warning when `tsc_freq_hz == 0`, recover all valid prefix chunks, and never emit corrupted MCAP CRC32 or truncated protobuf wire frames (pinned in Task 3).
2. **Non-localhost `Origin`/`Host`, malformed `Sec-WebSocket-Key`, or oversized HTTP request on `octulip_flight_console`:** Must reject cleanly with HTTP `403`/`400`/`413` and block any path traversal on `/api/artifact/*` without crashing (pinned in Task 4).
3. **Rapid/overlapping `inject_sigsegv` commands in the Chaos Switchboard:** Must serialize/reject concurrent crash workers cleanly, reap exited child processes with zero zombies (Windows & POSIX), and keep the console server alive (pinned in Task 4).
4. **`SpscTulipSupervisor::initialize_in_arena` called with `nullptr`, undersized buffer, or misaligned `std::byte*` after Sonar `cpp:S5008` fix:** Must return `false` safely with zero UB under `ASan+UBSan`/`TSan` (pinned in Task 1).
5. **`tools/export_public_core.ps1` after promoting `flight_telemetry` + `examples/flight_console/`:** Must continue excluding `extensions/ros2_ipc`, `paper/`, `ai/`, `security/license_manager.hpp`, `tools/`, and `*.bin` with `ZERO_PRIVATE_LEAKS_OK` (pinned in Task 2).

---

### Task 1: Faz 0 — SonarCloud `CRITICAL` Fixes, `README.md` `v2.5` Sync & Hygiene Commit

**Files:**
- Modify: `supervisor/spsc_tulip_supervisor.hpp` (`initialize_in_arena`)
- Modify: `include/telemetry/tla_trace.hpp` (`set_tla_trace_actor_id` disabled branch)
- Modify: `tests/test_spsc_tulip_supervisor.cpp`
- Modify: `README.md`
- Stage existing local edits: `.gitignore` (`graphify-out/`), `AGENTS.md` (mandatory `graphify` + living-docs rules)

**Interfaces:**
- Consumes: `octulip::core::BankPayload`, `octulip::core::POOL_COUNT`
- Produces: `[[nodiscard]] bool SpscTulipSupervisor::initialize_in_arena(std::byte* arena_base, size_t arena_bytes) noexcept` (plus inline `void*` forwarding overload? No — check callers via `graphify`: only `runtime/core_runtime_engine.hpp:114` and `tests/test_spsc_tulip_supervisor.cpp`, so use `std::byte*` directly with `alignof(BankPayload)` check and update caller if needed to avoid keeping `void*` and re-triggering Sonar `cpp:S5008`!).

- [ ] **Step 1: Write failing alignment/boundary test in `tests/test_spsc_tulip_supervisor.cpp`**
  - Add `TEST(SpscTulipSupervisorTest, RejectsNullUndersizedAndMisalignedArena)` asserting `initialize_in_arena(nullptr, 1024)` is `false`, `kRequired - 1` is `false`, `arena + 1` (misaligned `std::byte*`) is `false`, and aligned `std::byte*` of size `kRequired` is `true`.
- [ ] **Step 2: Run test to verify failure**
  - Run: `cmake --build build -j 4 --target test_spsc_tulip_supervisor && ctest --test-dir build -R SpscTulipSupervisor --output-on-failure`
  - Expected: FAIL (compile mismatch on `std::byte*` or misaligned test failing).
- [ ] **Step 3: Fix both SonarCloud `CRITICAL` findings and update `README.md`**
  - `supervisor/spsc_tulip_supervisor.hpp:93`: Change `initialize_in_arena(void* arena_base, size_t arena_bytes)` to `initialize_in_arena(std::byte* arena_base, size_t arena_bytes) noexcept`, check `(reinterpret_cast<std::uintptr_t>(arena_base) % alignof(octulip::core::BankPayload)) != 0` and return `false` if misaligned. Update `runtime/core_runtime_engine.hpp:114` only if it passes a non-`std::byte*` pointer.
  - `include/telemetry/tla_trace.hpp:181`: Add explicit comment `// Intentional no-op when OCTULIP_ENABLE_TLA_TRACE == 0.` inside `set_tla_trace_actor_id`.
  - `README.md`: Synchronize benchmark highlights & version history with `v2.5` verified results (`SpscTulipSupervisor` 0-CAS `21–25 ns`, `SingleHopRing` 56B `53 ns` WSL2 / `80 ns` Win vs `rigtorp`, `Seqlock` 1W-2R, `5/5` GenMC RC11 drivers, `benchmarks/preempt_rt/run_preempt_rt_suite.sh`, `ADR-0003` note).
- [ ] **Step 4: Run verification**
  - Windows: `cmake --build build -j 4 --target test_spsc_tulip_supervisor && ctest --test-dir build -R SpscTulipSupervisor --output-on-failure`
  - WSL2: `wsl -d Debian bash -lc 'nice -n 10 cmake --build build-tsan-linux -j 4 && TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 nice -n 10 ctest --test-dir build-tsan-linux -R SpscTulipSupervisor --output-on-failure'`
  - Expected: PASS (0 races, 0 errors).
- [ ] **Step 5: Commit**
  - `git add -- supervisor/spsc_tulip_supervisor.hpp include/telemetry/tla_trace.hpp tests/test_spsc_tulip_supervisor.cpp README.md .gitignore AGENTS.md` (+ `runtime/core_runtime_engine.hpp` only if modified)
  - `git commit -m "chore(v2.5): fix SonarCloud critical smells, sync README, and record graphify rules"`

---

### Task 2: Faz 1A — Public Promotion of `flight_telemetry` (`ADR-0003`)

**Files:**
- Create (canonical public copies): `include/flight_telemetry/octulip/ext/{telemetry_sample.hpp,flight_recorder.hpp,crash_dumper.hpp}`
- Create (canonical public reader): `examples/flight_console/flight_dump_reader.cpp`
- Create (canonical public tests): `tests/test_flight_telemetry.cpp`, `tests/test_flight_dump_reader.cpp`
- Modify (thin compat forwards so private builds don't duplicate code): `extensions/flight_telemetry/include/octulip/ext/{telemetry_sample.hpp,flight_recorder.hpp,crash_dumper.hpp}`
- Modify: `CMakeLists.txt` (add `OCTULIP_FLIGHT_TELEMETRY` option `ON` by default exposing `octulip_flight_telemetry` + alias `Octulip::FlightTelemetry`, building `octulip_flight_dump_reader` and tests when `BUILD_TESTING=ON`; keep `extensions/flight_telemetry` conditional clean with no duplicate target names)
- Modify: `tools/export_public_core.ps1` (update header comment to document promoted public `flight_telemetry` + `examples/flight_console/`, while keeping `^extensions(/|$)`, `^tools(/|$)`, and `*.bin` strictly forbidden)

**Interfaces:**
- Consumes: Existing `octulip::ext::flight` PODs (`TelemetrySample` 64B, `FlightPosePayload` 32B, `CoreMetricsPayload` 32B, `FlightStatePayload` 32B, `FlightDumpHeader` 64B, `FlightChunkHeader` 32B, `compute_fnv1a64`).
- Produces: Public CMake target `Octulip::FlightTelemetry`, executable `octulip_flight_dump_reader`, tests `FlightTelemetry` and `FlightDumpReaderIntegrity`.

- [ ] **Step 1: Move canonical headers, reader, and tests to public paths with thin compatibility forwards in `extensions/flight_telemetry/`**
  - Preserve `octulip::ext::flight` namespace and all `static_assert` ABI checks unchanged.
  - Ensure `extensions/flight_telemetry/include/octulip/ext/*.hpp` are 1-line `#include` forwards to the public headers (guarded against duplicate target registration in `CMakeLists.txt`).
- [ ] **Step 2: Wire `CMakeLists.txt` and `tools/export_public_core.ps1`**
  - Define `OCTULIP_FLIGHT_TELEMETRY` (`ON` by default), register `Octulip::FlightTelemetry`, `octulip_flight_dump_reader`, `FlightTelemetry`, and `FlightDumpReaderIntegrity` (generating all `.bin` fixtures at runtime).
  - Verify `tools/export_public_core.ps1` excludes `^extensions(/|$)`, `^tools(/|$)`, `^paper(/|$)`, `*.bin`, and includes `include/flight_telemetry` + `examples/flight_console`.
- [ ] **Step 3: Build & test Windows + WSL2**
  - Windows: `cmake --build build -j 4 --target octulip_flight_dump_reader test_flight_telemetry test_flight_dump_reader && ctest --test-dir build -R "FlightTelemetry|FlightDumpReaderIntegrity" --output-on-failure`
  - WSL2 (`ASan+UBSan` + `TSan`): run `FlightTelemetry` and `FlightDumpReaderIntegrity` via `nice -n 10`.
  - Dry-run export: `.\tools\export_public_core.ps1 -TargetDir C:\temp\octulip-core-sync -DryRun` → MUST print `ZERO_PRIVATE_LEAKS_OK`.
- [ ] **Step 4: Commit**
  - `git commit -m "feat(telemetry): promote flight_telemetry to public octulip-core per ADR-0003"`

---

### Task 3: Faz 1B — Zero-Dependency `--out-mcap` & `--out-pftrace` Exporters + `foxglove-layout.json`

**Files:**
- Create: `include/flight_telemetry/octulip/ext/trace_exporters.hpp`
- Create: `examples/flight_console/foxglove-layout.json`
- Modify: `examples/flight_console/flight_dump_reader.cpp`
- Modify: `tests/test_flight_dump_reader.cpp`

**Interfaces:**
- Consumes: `ParsedDump` (valid recovered `TelemetrySample` records, `header.tsc_freq_hz`, chunk integrity metadata) in `flight_dump_reader.cpp`.
- Produces:
  - `[[nodiscard]] bool export_flight_dump_mcap(const std::string& path, const std::vector<TelemetrySample>& samples, uint64_t tsc_freq_hz, const std::string& run_id, std::string& err_out)`
  - `[[nodiscard]] bool export_flight_dump_pftrace(const std::string& path, const std::vector<TelemetrySample>& samples, uint64_t tsc_freq_hz, const std::string& run_id, std::string& err_out)`
  - CLI flags on `octulip_flight_dump_reader`: `--out-mcap <path>`, `--out-pftrace <path>`, `--out-json <path>` (machine-readable summary for Task 4 console).

- [ ] **Step 1: Write failing tests in `tests/test_flight_dump_reader.cpp`**
  - `McapExportValidMagicCrcAndFoxglovePoseChannel`: generates chunked dump at runtime, invokes `--out-mcap`, verifies MCAP v0 leading/trailing magic (`\x89MCAP0\r\n`), chunk IEEE CRC32 integrity, presence of all 5 channels (`/octulip/pose`, `/octulip/metrics`, `/octulip/state`, `/octulip/events`, `/octulip/foxglove_pose` with schema `foxglove.PosesInFrame`), and valid JSON payloads.
  - `PftraceExportValidProtobufWireAndMarkers`: invokes `--out-pftrace`, decodes protobuf varints/length-delimited `TracePacket`s (`field 1` length-delimited), verifies `TrackDescriptor`, synthesized `[max(0, t_ns - latency_ns), t_ns]` `TrackEvent` slice, `DeadlineMiss` instant event on `missed_deadlines` increment, `ShieldActive`, `CrashMarker`, and counter tracks.
  - `ExportersHandleLegacyZeroTscAndTruncatedPrefix`: verifies `tsc_freq_hz == 0` prints stderr warning and succeeds using raw cycles; verifies truncated tail chunk recovers valid prefix samples into valid MCAP (passing CRC32) and valid `.pftrace` (no truncated protobuf record).
- [ ] **Step 2: Run tests to verify failure**
  - Run: `ctest --test-dir build -R FlightDumpReaderIntegrity --output-on-failure`
  - Expected: FAIL (`--out-mcap` / `--out-pftrace` unrecognized flags).
- [ ] **Step 3: Implement `trace_exporters.hpp`, wire CLI flags (`--out-mcap`, `--out-pftrace`, `--out-json`), and create `foxglove-layout.json`**
  - Uncompressed MCAP v0 writer with IEEE CRC32, JSON schemas, and analytical roll/pitch/yaw quaternion derivation for `foxglove.PosesInFrame` (never altering 64B `TelemetrySample`).
  - Minimal protobuf wire encoder emitting Perfetto `TracePacket`s (`TrackDescriptor`, `TrackEvent` slices/instants/counters).
  - Pre-configured `examples/flight_console/foxglove-layout.json` referencing `/octulip/foxglove_pose`, `/octulip/pose`, `/octulip/metrics`, and `/octulip/events`.
- [ ] **Step 4: Run tests (Windows + WSL2 `ASan+UBSan`)**
  - Expected: PASS (`FlightDumpReaderIntegrity` 100% green, 0 sanitizer errors).
- [ ] **Step 5: Commit**
  - `git commit -m "feat(telemetry): add zero-dep MCAP v0, Perfetto pftrace exporters and Foxglove layout"`

---

### Task 4: Faz 1C (Backend) — `octulip_flight_console` HIL Server, Chaos Switchboard & Isolated `SIGSEGV` Crash Worker

**Files:**
- Create: `examples/flight_console/flight_console_server.cpp`
- Create: `tests/test_flight_console_e2e.cpp`
- Modify: `CMakeLists.txt` (build `octulip_flight_console` + `FlightConsoleE2E` test when `BUILD_TESTING=ON`; optional MuJoCo detection with mandatory analytical quadrotor plant fallback)

**Interfaces:**
- Consumes: `Octulip::FlightTelemetry` (`FlightRecorder`, `CrashDumper`, `trace_exporters.hpp`), `SpscTulipSupervisor`, `include/net/ws_minimal.hpp`, `octulip_flight_dump_reader`.
- Produces:
  - Binary `octulip_flight_console [--port 8787] [--web-dir <path>] [--scratch-dir <path>] [--headless-ticks N]`
  - Isolated child CLI mode: `octulip_flight_console --crash-worker <dump_path>` (writes real `CrashDumper` chunked `flight_dump.bin` on real fault signal `SIGSEGV`/`SEH`)
  - HTTP endpoints (strict localhost `Origin`/`Host`, `1 MiB` body cap, `64 KiB` header cap):
    - `GET /`, `GET /styles.css`, `GET /app.js`, `GET /oscilloscope.js`, `GET /quadrotor_view.js` (allowlisted static files only)
    - `GET /api/artifact/{mcap,pftrace,bin,layout}` (allowlisted only — zero path traversal)
    - `GET /api/postmortem` (latest verified `flight_dump_reader --out-json` summary)
  - WebSocket JSON telemetry frames (`10–60 Hz` throttled view over 1 kHz HIL loop) & Chaos commands: `{"cmd":"chaos","target":"heap_churn|io_saturation|wind_impulse|inject_sigsegv","enabled":true}`.

- [ ] **Step 1: Write failing E2E tests in `tests/test_flight_console_e2e.cpp`**
  - `CrashWorkerProducesValidFnv1a64Dump`: runs `octulip_flight_console --crash-worker <tmp_bin>` (non-zero/signal exit expected), invokes `octulip_flight_dump_reader --out-json --out-mcap --out-pftrace`, asserts valid header, valid chunk FNV-1a64, and non-empty exports.
  - `RejectsNonLocalhostOriginAndPathTraversal`: starts server on ephemeral localhost port, sends HTTP request with `Origin: https://evil.example` (expects `403`), malformed `Sec-WebSocket-Key` (expects `400`), and `GET /api/artifact/../../etc/passwd` (expects `400`/`404`).
  - `SerializesOverlappingCrashRequestsAndReapsChild`: issues two concurrent `inject_sigsegv` triggers, verifies one completes cleanly with valid dump, the overlapping request is rejected cleanly (`busy`), and the parent server stays healthy.
- [ ] **Step 2: Run test to verify failure**
  - Expected: FAIL (`octulip_flight_console` target not yet built).
- [ ] **Step 3: Implement `examples/flight_console/flight_console_server.cpp` and register CMake targets**
  - Reuse `include/net/ws_minimal.hpp` directly (zero duplicated socket/handshake code).
  - Analytical Quadrotor 1 kHz HIL loop running Octulip (`SpscTulipSupervisor` + `FlightRecorder`) vs. honest `malloc + std::mutex` **Ghost Baseline** under identical wind disturbances (zero artificial sleeps!).
  - Platform-safe isolated child spawn & reap (`CreateProcess` on Windows, `fork`/`execvp` + `waitpid` on POSIX) with atomic `crash_in_flight_` guard.
- [ ] **Step 4: Run E2E & sanitizer verification**
  - Run `ctest --test-dir build -R FlightConsoleE2E --output-on-failure` (unsanitized build for real `SIGSEGV` capture; HTTP/security tests also run under WSL2 `ASan+UBSan` with `ASAN_OPTIONS=handle_segv=0`).
  - Expected: PASS.
- [ ] **Step 5: Commit**
  - `git commit -m "feat(console): add C++26 Flight-Test Console server, Chaos Switchboard and SIGSEGV worker"`

---

### Task 5: Faz 1C/1D (Frontend + QA) — Aerospace Flight-Test Console UI & Full Verification

**Required Skills (read `SKILL.md` BEFORE writing UI code):** `ui-ux-pro-max`, `frontend-design`, `design-taste-frontend`, `web-design-guidelines`.

**Files:**
- Create: `examples/flight_console/web/index.html`
- Create: `examples/flight_console/web/styles.css`
- Create: `examples/flight_console/web/app.js`
- Create: `examples/flight_console/web/oscilloscope.js`
- Create: `examples/flight_console/web/quadrotor_view.js`

**Interfaces:**
- Consumes: WebSocket JSON telemetry frames, `POST/WS` Chaos commands, `/api/postmortem`, `/api/artifact/{mcap,pftrace,bin,layout}` from Task 4.
- Produces: Zero-dependency Aerospace Dual-Theme UI (`Aerospace Dark` `#0B0E14` default + `High-Contrast Light` `#F8FAFC` toggle) with zero neon/arcade cues.

- [ ] **Step 1: Read the 4 mandatory GUI skills (`ui-ux-pro-max`, `frontend-design`, `design-taste-frontend`, `web-design-guidelines`)**
- [ ] **Step 2: Build the zero-dependency ES-Module UI (`index.html`, `styles.css`, `app.js`, `oscilloscope.js`, `quadrotor_view.js`)**
  - **Typography & Theme:** `IBM Plex Mono` / monospace `tabular-nums` metrics, crisp `1px` technical grid (`#232B38` dark / `#CBD5E1` light), semantic colors only (`#00B4D8` nominal, `#F59E0B` shield/warn, `#EF4444` deadline-miss/crash).
  - **Panels:** (1) Precision Quadrotor HIL Canvas2D 3D/isometric projection with **Ghost Baseline** deviation vector, (2) 60fps DPR-scaled Latency Oscilloscope (`p50`/`p99`/`p99.9`/`max` + horizontal `1.0 ms` deadline line), (3) **Chaos Switchboard** (`Heap Churn`, `I/O Saturation`, `Wind Impulse`, `Inject Worker SIGSEGV`), (4) Post-Mortem Black-Box Drawer (verification status badge, FNV-1a64 digest, microsecond pre-crash scrubber, 1-click `.mcap` / `.pftrace` / `foxglove-layout.json` / `.bin` downloads).
  - **Accessibility & Web Guidelines:** Keyboard-accessible controls, `aria-live` status updates on crash/recovery, high contrast ratios (`>= 4.5:1`), `prefers-reduced-motion` respected.
- [ ] **Step 3: Live browser visual QA (`browser` subagent)**
  - Start `octulip_flight_console --port 8787`, inspect at `1440×900` and `1248×800` in both **Aerospace Dark** and **High-Contrast Light** themes, verify live waveform updates, trigger `Wind Impulse` + `Inject Worker SIGSEGV`, confirm Post-Mortem Drawer opens with valid FNV-1a64 digest and working download links, and confirm `0` console/network errors.
- [ ] **Step 4: Hot-path zero-regression check + `graphify` refresh + export dry-run**
  - Verify `bench_single_hop_vs_rigtorp` and `bench_tulip_mpmc_vs_rmw_free` show no regression vs. `v2.5` baseline (`53 ns` WSL2 / `80 ns` Win `SingleHopRing`, `21–25 ns` `SingleOwner`).
  - Run `graphify update .` and `.\tools\export_public_core.ps1 -TargetDir C:\temp\octulip-core-sync -DryRun` (`ZERO_PRIVATE_LEAKS_OK`).
  - Check `0` private manuscript/conference/commercial-vertical hits across all added/modified public files.
- [ ] **Step 5: Commit**
  - `git commit -m "feat(console): add zero-dep Aerospace Flight-Test Console ES-module UI"`
