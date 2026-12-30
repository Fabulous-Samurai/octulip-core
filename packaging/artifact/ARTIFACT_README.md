# Octulip Core v2.4.2 — Reproducible Academic Artifact

This package contains the open-core source code, formal verification models, and single-command evaluation harness for **Octulip Core v2.4.2** (`Fabulous-Samurai/octulip-core`).

> **Scope Note:** Private/commercial monorepo modules (`extensions/`, `ai/`, `colony/`, `gpu/`, `tools/`, `ue5/`, `paper/`, `security/license_manager.hpp`, `security/ed25519_v2.hpp`) are intentionally excluded from this public open-core artifact.

---

## 1. Checksum Verification

Verify the archive checksum before unpacking, and verify the internal file manifest after unpacking:

```bash
# 1. Verify tarball integrity
sha256sum -c octulip-v2.4.2-artifact.tar.gz.sha256

# 2. Unpack and verify every file inside the artifact
tar -xzf octulip-v2.4.2-artifact.tar.gz
cd octulip-v2.4.2-artifact
sha256sum -c SHA256SUMS.txt
```

On Windows PowerShell:

```powershell
Get-FileHash .\octulip-v2.4.2-artifact.tar.gz -Algorithm SHA256
```

---

## 2. Single-Command Artifact Evaluation

### Linux / WSL2

```bash
bash ./verify/artifact_eval.sh
# Require Java (TLC2) and MuJoCo headless binary with zero skips:
bash ./verify/artifact_eval.sh --strict
```

### Windows 11 + WSL2 Debian (Sequential, 0 Skips)

```powershell
powershell -ExecutionPolicy Bypass -File .\verify\artifact_eval.ps1
```

Both entrypoints execute the 4 verification stages sequentially (never running Windows and WSL2 heavy tasks concurrently):

1. **Stage 1 — Lean 4 Machine-Checked Core Proofs (`verify/lean4/`):** Runs `lake build` across all `OctulipCore` modules and asserts `0` occurrences of `sorry`, `axiom`, or `admit`.
2. **Stage 2 — TLA+ / TLC2 Model Checking (`specs/`):** Runs all 6 positive models (`OctulipSupervisor`, `OctulipProtocol`, `FractalPingPong`, `AtomicOrbitModel`, `HannibalBarca`, `ChaseLevDeque`) expecting exit `0`, plus the `ChaseLevBuggy` negative control expecting exit `12` (`Invariant UniqueHandover is violated`).
3. **Stage 3 — GenMC RC11 Stateless Model Checking (`verify/`):** Runs `genmc -rc11` on `genmc_seqlock.cpp`, `genmc_spsc.cpp`, and `genmc_chase_lev.cpp`.
4. **Stage 4 — MuJoCo 4.1.0 Headless Benchmark (`benchmarks/sector_branch/`):** Runs `--headless --steps=2000` on scenario `0` (Slalom) and scenario `2` (Storm) when `octulip_mujoco_race_server` is built/available, asserting `0` Octulip deadline misses and `0` dropped telemetry samples.

---

## 3. Manual Component Verification

### A. Lean 4 Core Proofs (Lean `v4.37.1`, Zero External Dependencies)

```bash
cd verify/lean4
lake build
grep -rnE '\b(sorry|axiom|admit)\b' OctulipCore/ && exit 1 || echo "0 sorry/axiom/admit"
```

### B. TLA+ / TLC2 (`specs/`)

Download `tla2tools.jar` `v1.7.4` (expected SHA-256 `936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88`) and run from `specs/`:

```bash
cd specs
for pair in \
  "OctulipSupervisor.cfg OctulipSupervisor.tla" \
  "OctulipProtocol.cfg OctulipProtocol.tla" \
  "FractalPingPong.cfg FractalPingPong.tla" \
  "AtomicOrbitModel.cfg AtomicOrbitModel.tla" \
  "HannibalBarca.cfg HannibalBarca.tla" \
  "ChaseLev.cfg ChaseLevDeque.tla"
do
  set -- $pair
  java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config "$1" "$2"
done
# Negative control (expected exit code 12):
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config ChaseLevBuggy.cfg ChaseLevBuggy.tla
```

### C. GenMC RC11 (`verify/`)

```bash
genmc -rc11 -- verify/genmc_seqlock.cpp
genmc -rc11 -- verify/genmc_spsc.cpp
genmc -rc11 -- verify/genmc_chase_lev.cpp
```

### D. Zero-Dependency Header-Only Smoke & C++26 Sanitizer Builds

**1. Zero-dependency header-only consumer (`Octulip::octulip_core`, no DuckDB/Highway/GTest needed):**

```bash
cmake -S . -B build-header -G Ninja -DOCTULIP_HEADER_ONLY=ON
cmake --install build-header --prefix ./_install_check
```

**2. Full C++26 build + Sanitizers (`ASan+UBSan` and `TSan`, Clang >= 19, Highway, SQLite3, DuckDB, GTest):**

```bash
# ASan + UBSan
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOCTULIP_ENABLE_SANITIZERS=ON
cmake --build build-asan -j 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build-asan -L fast -j 2 --output-on-failure

# TSan
cmake -S . -B build-tsan -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOCTULIP_ENABLE_TSAN=ON
cmake --build build-tsan -j 4
TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" \
ctest --test-dir build-tsan -L fast -j 2 --output-on-failure
```

---

## 4. Citation

See `CITATION.cff` and `zenodo.json` at the root of this artifact for citation and archival deposit metadata.
