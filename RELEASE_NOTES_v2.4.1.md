# Octulip Core v2.4.1

Maintenance, security-hardening, formal-proof alignment, and lean-codebase release following `v2.4.0`.

## Highlights

- **Full `#1–#20` Audit Remediation (Core, C-API, SHM IPC, Servers & CI):**
  - **Core & Memory Safety:** Added `OctahedralMemorySupervisor::reset()` before `pinned_arena_` unmap (`shutdown()` / failed init), atomic `initialized_` guards, `state_mutex_`-scoped `record_epoch_telemetry` + `active_bandit_arm()`, neighbor-only quarantine rerouting in `MemoryPruningEngine`, `std::atomic<uint64_t>` `SpscRing` indices, `DuckDBSuccess` write verification + `flush_batch_size >= 1`, `wait_idle()` timeout clamping, and `std::call_once` VEH registration.
  - **Cross-Process SHM IPC:** Enforced `O_EXCL` / `ERROR_ALREADY_EXISTS` collision rejection on `OwnerCreate`, `ready_flag` acquire-first ordering on `Attach`, clock-skew-safe `is_owner_alive()`, `ShmSeqlockChannel::read()` null guard + `try_read_bounded()`, and `alignof(T) <= 64` check on `ShmSpscChannel`.
  - **C-API Hardening:** Fixed `__restrict` aliasing UB and `channel` bit-16 leakage in `octulip_encrypt_packet`/`decrypt_packet`; full 48B payload copy in `octulip_push_packet`/`pop_packet`; removed global hot-path `g_engine_state_mutex` and unused `io_pump`; added `try/catch` and `!is_running()` guards on `octulip_ecs_dispatch_system`.
  - **Network Security & Deduplication:** Unified hardened C++ WebSocket stack in `include/net/ws_minimal.hpp` (RFC 6455, strict localhost-only `Origin`/`Host`, `SIGPIPE`/`MSG_NOSIGNAL`, bounded non-blocking handshakes) and hardened `examples/rwkv7_ide_server.cpp`.
  - **CI & Lean Codebase:** Extracted `.github/actions/setup-deps/action.yml`, added `verify/genmc_chase_lev.cpp` to `genmc.yml`, removed `specs/tla2tools.jar` (now SHA-256-verified cached `v1.7.4` in CI), removed 42 dead/duplicate/experimental `#20` files while keeping `colony/atomic_supervisor.hpp` (`-19.5K` lines / `~5 MB` saved in monorepo).
- **Chunked v2 Black-Box Telemetry (Private Extension):** Per-chunk `FNV-1a64` partial crash recovery, tear-free guard slot, calibrated `tsc_freq_hz` header timestamps, structured 32B payload schemas (`FlightPose`/`CoreMetrics`/`FlightState`), and POSIX subprocess `SIGFPE` crash-dump test.
- **IEEE Paper Synchronization (`paper/main.typ`):** Updated to `v2.4.1` with all 7 live TLC2 specs, 9 pure-stdlib Lean 4 core proof modules (38 theorems, `0 sorry`), v2.4.0 A/B micro-optimizations (`Seqlock<56B>` `10.4–14.0×` reader gain), ARM64 Neoverse-N2 soak results (`premature_wait_idle: 790 → 0`), and 14/14 green dual-repo CI.
- **Private `extensions/ros2_ipc/` 2-Process SHM Demo:** Real OS cross-process `octulip_shm_plant_sim` ↔ `octulip_shm_controller_node` closed-loop demo (`p50 = 500 ns`, `p99 = 1.6 µs` RTT, `0` corrupt, chunked-v2 black-box verified).

## Verification

- **Windows 11 (`build_flight_on`, 0-alloc active + DuckDB):** `31/31` `-L fast` PASS, `test_CoreRuntimeDuckDB` PASS, `test_WorkStealing` `7/7` PASS.
- **WSL2 Debian Clang 19.1.7:** `ASan+UBSan` (`29/29` fast + `CoverageGaps` `29/29` + `test_flight_dump_reader` `6/6`), `TSan` (clean with `.github/tsan.supp`), Lean 4 (`23/23` jobs, `0 sorry`).
- **GitHub Actions (pre-tag):** `octulip` & `octulip-core` both green on `Octulip CI` and `CodeQL`.
