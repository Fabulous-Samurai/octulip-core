# Octulip `v2.4.0` Release Notes

**Release Date:** 28 December 2026  
**Scope:** Open-Core (`octulip-core`) & Full Monorepo (`octulip`)

---

## Highlights

### 1. Lean 4 Machine-Checked Core Proofs (`verify/lean4/` — Lean `v4.37.1`)
- Added **9 pure-stdlib Lean 4 proof modules** totaling **38 verified public theorems** (`0` errors, `0` warnings, `0` `sorry` / `axiom` / `admit`), automated in GitHub Actions (`lean4-proofs` job):
  - `Topology.lean` (6), `Supervisor.lean` (5), `TieredMemory.lean` (3), `ReorderBuffer.lean` (3), `SpscTheorem.lean` (3), `ChaseLev.lean` (5), `Seqlock.lean` (4), `HardenedCodec.lean` (5), `ShmIpc.lean` (4).

### 2. Hardware-Verified Core A/B Micro-Optimizations
Measured on bare-metal Windows 11 (`clang++ -std=c++26 -O3 -maes -mpclmul -mavx2 -mfma`, two independent runs):
- **`Seqlock<OctulipTelemetrySnapshot>` (56B) Single-64B-Cache-Line Layout:** `1W-2R` reader throughput improved **10.4–14.0×** (`3.29–3.72` → `34.23–51.94 M/s`), retry rate collapsed from **`90.3–92.0%` to `24.8–35.9%`**, writer throughput **+18.5–28.8%**.
- **`WorkStealingRuntime` Power-of-2 Bitmask Dispatch:** **4.69–5.13×** faster (`5.24–6.62` → `1.12–1.29 ns/op`).
- **`BoundedMpmcRing<OctulipTask>::Cell alignas(64)`:** **1.37–1.50×** across `1P/1C`, `2P/2C`, `4P/4C` (Run 1 `2P/2C`: **2.11×**).
- **`Q3` Hypercube XOR Neighbor Lookup:** **17.0–17.5%** faster (`3.22–3.24` → `2.65–2.69 ns/op`).

### 3. Cross-Process Shared-Memory IPC (`include/ipc/`)
- Added zero-dependency, ASLR-safe, offset/index-only shared memory backing (`ShmArena`, `ShmSeqlockChannel`, `ShmSpscChannel`) for Windows (`CreateFileMappingA`/`MapViewOfFile`) and POSIX/Linux (`shm_open`/`mmap`/`mlock`).
- Enforces OS-level read-only subscriber mappings (`PROT_READ` / `FILE_MAP_READ`), compile-time `FNV-1a64` layout hash validation, `ready_flag` gating, and heartbeat liveness checks.
- Verified with real multi-process tests (`test_shm_ipc.cpp`) under Windows, Linux `ASan+UBSan`, and Linux `TSan`.

### 4. Open-Core CMake Modularization & Hardening
- Exported zero-dependency header-only **`Octulip::octulip_core`** `INTERFACE` target (`cxx_std_26`).
- Added **`OCTULIP_ENABLE_LICENSING`** (auto-disables cleanly when `security/license_manager.hpp` is absent) and **`OCTULIP_BUILD_GPU`** options; fixed `CMakeLists.txt` `install()` layout with automated CI `install-smoke` verification.
- Fixed `HardenedCodec` per-block 2-round keystream + `128→64` XOR fold (`48/48` byte tamper rejection), reduced `ChaseLevDeque` default heap (`16 MiB` → `256 KiB/worker`) and added non-owning `std::span<Cell>` constructor, added Linux `/sys/devices/system/cpu` SMT/hybrid discovery and safe clamped `SCHED_FIFO(80)`.
- Added stateless RC11 driver `verify/genmc_chase_lev.cpp`.

### 5. Cross-Platform MuJoCo 4.1.0 `--headless` 3-Stack Benchmark
- Replaced `std::mutex` with lock-free `Seqlock<RaceTelemetryFrame>`, added ARM64/Linux cycle timers + affinity + `mlockall`, and bundled self-contained `benchmarks/sector_branch/assets/x2_sim.xml`.
- Measured on `10,000` steps (`500 Hz`, `dt=2ms`):
  - **SLALOM:** `Octulip_Core_TMA` `p50=71.1 ns`, `p99.9=314.7 ns`, `drops=0` vs. `Industry` `p99.9=3,486.6 ns` vs. `Legacy` `p99.9=376,913.2 ns`, `drops=3,645`.
  - **STORM:** `Octulip_Core_TMA` `p50=66.2 ns`, `p99.9=490.5 ns`, `drops=0` vs. `Industry` `p99.9=3,779.3 ns` vs. `Legacy` `p99.9=825,454.3 ns`, `drops=3,719`.

### 6. Private Commercial Extensions (`octulip` monorepo only)
- Optional `extensions/flight_telemetry` (`FlightRecorder` → `ColdArena`/`BufferShieldArena` → `CrashDumper` FNV-1a64) wired directly into `octulip_mujoco_race_server --headless --dump=<path>` and verified end-to-end with `octulip_flight_dump_reader`.
- Added `extensions/ros2_ipc` (`OctulipControlCmd64`, `OctulipImuState64`, `OctulipPetalFrame16K`, `OctulipPodCodec` / `rclcpp::TypeAdapter` bridge, `OctulipRos2Gateway`, `PriorityCallbackQueue`).

### 7. Earlier v2.4 Packaging & IEEE Benchmark Figures
- **IEEE Paper Source Packaging (`paper/`):** Split embedded bibliography into standalone `paper/references.bib` (30 entries, including the full 4-author RTAS 2026 entry `sullivan2026perbank`, pp. 167--179) and clean `paper/main.typ` compiling to `octulip_ieee_v24.pdf` via `typst compile --root . paper/main.typ octulip_ieee_v24.pdf`.
- **Offline Black-Box Flight Dump Reader (`octulip_flight_dump_reader`):** Standalone C++26 CLI with zero `octulip-core` runtime dependency verifying 64B `FlightDumpHeader`, `compute_fnv1a64()`, truncated tails, and bit-flips, with `CSV`, 5-table `DuckDB`, and `Parquet (ZSTD)` exports (`FlightDumpReaderIntegrity` CTest suite).
- **Unified Hub (`octulip_hub`) & Telemetry Pipeline:** Added `3d-server` / `3d` alias (`127.0.0.1:9001`), multi-build fallback path resolution (`build/`, `build_flight_on/`, `build-ext-telemetry/`), 5-table `ASOF LEFT JOIN` (`last_cargo_state`, `last_checkpoint_id`, `ms_since_state_change`), and leak-free `run_id` shadow-mode `LinUCB` evaluator (`tools/eval_linucb_shadow.py`).
- **Pre-Built Release Matrix:** Windows `x86_64` (`.zip`), Linux `x86_64` (`.tar.gz`), Linux `aarch64` (`.tar.gz`), plus `SHA256SUMS.txt`.
- **Finalized Benchmark Figures (IEEE v2.4):**
  - **16 KB `PetalSwap` (1M iterations, cross-core):** `p50 = 22.7 ns`, `p99 = 23.6 ns`, `p99.9 = 29.1 ns`, `p99.99 = 182.3 ns` (**16.9×** faster `p99.9` vs. `mimalloc v3.7.2` cross-core `491.1 ns`).
  - **DeepMind MuJoCo 4.1.0 (50k Humanoid steps):** `p50 = 127.1 ns`, `p99 = 181.7 ns` (vs. `486.2 ns`), `p99.9 = 2,665.5 ns`, `>5 µs misses = 19` (`0.04%` vs. `0.11%`), **VTune L3 Bound = `0.3%`** vs. `2.1%` (**7.0×** lower).

---

## Reproducibility
```bash
# Lean 4 machine-checked core proofs (38 theorems, 0 sorry)
cd verify/lean4 && lake build

# Cross-platform build & tests
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build -LE wcet --output-on-failure

# Pure C++26 + MuJoCo 4.1.0 headless benchmark
./benchmarks/sector_branch/build/octulip_mujoco_race_server --headless --steps=10000 --scenario=0 --csv=slalom.csv
```
