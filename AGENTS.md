## CRITICAL BUG LOG (FOUND & FIXED)
- **[FIXED — 2026-12-23 | `ef69dc9`]** `CoreStatsTest.TelemetryAndWorkStealing` (`tests/test_core_stats.cpp` ↔ `c_api/octulip_c_api.cpp:115`): Arka plandaki `AsyncDBPump` (`ctx->io_pump`) thread'i ile testteki `consumer` thread'i aynı `ctx->ring_buffer` (`ReorderBuffer<64>`) üzerinden `commit_next()` çağırıyordu. `io_pump`'ın tükettiği paketler testteki `pushed_count` sayacından düşülmediği için TSan altında `pushed_count > 0` kalıcı oluyor ve `consumer.join()` sonsuza (30 sn timeout'a) takılıyordu. **Çözüm:** `pushed_count` kaldırıldı; `consumer` döngüsü `while (octulip_pop_packet(handle, &out_pkt) || !pushing_done.load(std::memory_order_acquire))` olarak güncellendi (`TSan 29/29 PASS`).
- **[FIXED — 2026-12-23 | `614a8c3` / `f3b1866`]** `Seqlock<T>` & C-ABI (`include/telemetry/seqlock.hpp`, `include/telemetry/octulip_telemetry_abi.h`): Kelime bazlı `std::atomic<uint64_t>` lock-free erişim ve C-ABI boyut/hizalama kontratının derleme zamanında garanti edilmemesi riski. **Çözüm:** `std::atomic<std::uint64_t>::is_always_lock_free` static_assert'i (`seqlock.hpp`) ve `sizeof`/`alignof` C-ABI assert'leri (`octulip_telemetry_abi.h`) eklendi.

---

# AGENTS.md — Octulip Autonomous Agent Guidelines

This repository (`octulip`) is a C++26 lock-free memory manager, runtime kernel, and telemetry/AI engine verified with `ASan+UBSan`, `TSan`, and `GenMC` / `TLA+`.

## 1. Environment & Tooling
- **OS / Build:** Windows 11 + WSL2 Debian, `Clang 19.1.7`, `CMake`, `Ninja`.
- **Sanitizer Builds (WSL2):**
  - `build-asan-linux` (`ASan + UBSan`)
  - `build-tsan-linux` (`TSan`)
- **Headless Invocation:** When calling `opencode run` from piped shells on Windows, always close stdin (`$null | opencode run ...` in PowerShell or `< NUL` in cmd) so the CLI does not block waiting for EOF.

## 2. Hard Engineering Rules (Do NOT Violate)
- **Zero-UB Concurrency:** Never use non-atomic `memcpy` on shared payloads inside seqlocks or lock-free slots. Use `std::atomic<uint64_t>` word-by-word operations with explicit `release`/`acquire` fences (see `include/telemetry/seqlock.hpp`).
- **State Machine Transitions:** Always complete payload/header writes **before** publishing a state transition with `std::memory_order_release` (see `protocol/reorder_buffer.hpp` and `supervisor/memory_supervisor.hpp`).
- **Sanitizer Hygiene:** Never override global `operator new`/`delete` unconditionally in tests; guard custom overrides with `__SANITIZE_ADDRESS__` / `__SANITIZE_THREAD__` (see `tests/test_octulip_industrial_suite.cpp`).
- **WSL2/Linux Portability:** Use `GTEST_SKIP()` for hardware/Power API checks that legitimately return `0.0` or missing cores under WSL2 (see `tests/test_rt_guard.cpp`).
- **Line Endings:** All `.sh` scripts under `specs/` must use **LF** line endings (`\n`), never CRLF.
- **Critical Bug Logging:** Whenever a critical bug is found (data race, deadlock, UB, C-ABI break), always prepend it to the `## CRITICAL BUG LOG (FOUND & FIXED)` section at the top of `AGENTS.md` with date, commit hash, root cause, and fix.

## 3. Safe Routine Tasks ("Ayak İşleri")
Agents may execute these focused tasks independently and report a concise diff summary:
1. Clean up compiler warnings (e.g., `-Wunused-variable` in `tests/sprint9_reorder_buffer.cpp`, `tests/sprint8_test_secure_cell.cpp`).
2. Harden `.github/workflows/ci.yml` (`permissions: contents: read`, `concurrency:`, `timeout-minutes:`, `CMAKE_SHARED_LINKER_FLAGS`, `shell: bash` + `set -euo pipefail`).
3. Maintain read-only audits of lock-free headers (`include/`, `protocol/`, `supervisor/`) for UB, memory ordering, or ABA edge cases.
4. Keep `specs/genmc/` models and `run_genmc.sh` accurate with distinct test values and explicit assertion checks.

## 4. Verification Checklist Before Finishing
- Keep diffs minimal and scoped strictly to the assigned task.
- Do **not** touch unrelated modules or refactor working hot-paths without explicit request.
- If modifying C++ code, verify in WSL2 when possible:
  ```bash
  cmake --build build-tsan-linux --parallel
  TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 ctest --test-dir build-tsan-linux -L fast --output-on-failure
  ```
- Report changed files, root cause, and any remaining risks concisely.
- **Completion Signal:** Always end your final output with a single standalone line: `DONE: <task_name>` (or `BLOCKED: <task_name> - <reason>` if you cannot finish).
