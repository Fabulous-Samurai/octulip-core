# Build and Reproducibility

## 1. Windows (Clang / MSYS2)

```powershell
# Configure & build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# Run full test suite (WCET gates run serially with RUN_SERIAL TRUE)
ctest --test-dir build -j4 --output-on-failure

# Run tests excluding WCET gates
$env:OCTULIP_WCET_SKIP_GATES = "1"
ctest --test-dir build -LE wcet --output-on-failure
```

## 2. Linux (`ASan+UBSan` & `TSan`)

```bash
# Dependencies (Ubuntu / Debian)
sudo apt-get update
sudo apt-get install -y cmake ninja-build clang libomp-dev libhwy-dev libsqlite3-dev libgtest-dev curl unzip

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

## 3. ARM64 Weak-Memory Soak Dispatch

On GitHub Actions, dispatch `.github/workflows/arm64-soak.yml` manually with `seconds_per_stage` (default `30`s for `Release-O3`; `TSan` runs `15`s/stage). Locally on ARM64 Linux:

```bash
cmake -S . -B build-soak -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-soak --target soak_arm64_weak_memory --parallel
./build-soak/soak_arm64_weak_memory --seconds=30
```

## 4. Unified Hub (`octulip_hub.exe`)

A single CLI entry point for inspecting build status, running tests, launching the 3D/IDE server, and exporting flight dumps without altering core hot-path or WCET gates:

```powershell
cmake -S . -B build
cmake --build build --target octulip_hub

.\build\octulip_hub.exe status
.\build\octulip_hub.exe tests         # add --all to include WCET gates
.\build\octulip_hub.exe run ide-server
.\build\octulip_hub.exe run dump-reader -- --input build-ext-telemetry/sample_flight_dump.bin --out-csv out.csv
.\build\octulip_hub.exe ab-check
```
