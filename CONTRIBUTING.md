# Contributing to Octulip Core

Thank you for your interest in contributing to **Octulip Core**. Every change is evaluated against strict determinism, zero-allocation hot-path, sanitizer, and formal verification invariants.

## Build Requirements

* **Compiler:** Clang supporting **C++26** (CI uses Clang on `ubuntu-latest` / `ubuntu-24.04-arm`; Windows reference builds use Clang 23.1.5 / MSYS2).
* **Build System:** CMake (`>= 3.28` on `octulip-core`) and Ninja (recommended).
* **Core Dependencies:** `libomp-dev`, `libhwy-dev` (Google Highway), `libsqlite3-dev`, `libgtest-dev`.
* **Optional Dependencies:** DuckDB C API shared library (v2.0.0), Java JRE (for TLA+/TLC2 model checking).

### Dependency Management Note

C++ dependencies (DuckDB v2.0.0, Google Highway, MuJoCo, Tracy) are pinned explicitly via CMake / `FetchContent` or system packages rather than `vcpkg.json` or `conanfile.txt` to preserve deterministic ABI boundaries across Windows, Linux x86-64, and ARM64 runners.

## Standard Build & Test Workflow

```bash
# Configure (Release, FlightTelemetry extension OFF by default)
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release

# Build
cmake --build build --parallel

# Run CTest excluding timing-sensitive WCET gates
OCTULIP_WCET_SKIP_GATES=1 ctest --test-dir build -LE wcet --output-on-failure
```

To run the full suite including serialized WCET gates on a quiet, bare-metal machine:

```bash
ctest --test-dir build -j4 --output-on-failure
```

### Sanitizer Builds (Linux)

```bash
# ASan + UBSan
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g" \
  -DCMAKE_SHARED_LINKER_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
cmake --build build-asan --parallel
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" \
UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
OCTULIP_WCET_SKIP_GATES=1 \
ctest --test-dir build-asan -LE wcet --output-on-failure

# TSan
cmake -S . -B build-tsan -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g" \
  -DCMAKE_SHARED_LINKER_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g"
cmake --build build-tsan --parallel
TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:suppressions=${PWD}/.github/tsan.supp" \
OCTULIP_WCET_SKIP_GATES=1 \
ctest --test-dir build-tsan -LE wcet --output-on-failure
```

## Formal Verification (TLA+ / TLC2)

If you modify concurrency primitives, memory ordering, supervisor phases, or work-stealing logic, run the TLC2 models from `specs/`:

```bash
cd specs
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config OctulipSupervisor.cfg OctulipSupervisor.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config OctulipProtocol.cfg OctulipProtocol.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config FractalPingPong.cfg FractalPingPong.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config AtomicOrbitModel.cfg AtomicOrbitModel.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config HannibalBarca.cfg HannibalBarca.tla
java -XX:+UseParallelGC -cp tla2tools.jar tlc2.TLC -workers auto -cleanup -config ChaseLev.cfg ChaseLevDeque.tla
```

Also verify the negative control (`ChaseLevBuggy.tla`) still exits with code `12` and reports `Invariant UniqueHandover is violated`.

## Pull Request Checklist

Before opening a pull request, ensure:

* [ ] `OCTULIP_WCET_SKIP_GATES=1 ctest --test-dir build -LE wcet --output-on-failure` passes.
* [ ] Zero regressions under **ASan+UBSan** and **TSan** (watch for enum range UB and data races).
* [ ] **SonarCloud** Quality Gate remains green (no new issues, no `// NOSONAR` suppressions, no broadened `sonar.exclusions`).
* [ ] Hot-path invariants untouched unless explicitly scoped: `memory_order_*`, `SpscRing<64B>`, `compute_fnv1a64()`, `WCET` gates, `OCTULIP_EXT_FLIGHT_TELEMETRY=OFF` default, and `c_api/octulip_c_api.h` ABI.
* [ ] All 6 positive TLA+/TLC2 models pass if concurrency or state-machine code was touched.
* [ ] Test additions do not unnecessarily multiply template instantiations of tiered allocators (which inflate `llvm-cov` branch denominators).
