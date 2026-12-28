# Verification and Benchmarks

Every concurrency and latency claim in Octulip is backed by formal model checking, sanitizer/soak runs, and serialized `RDTSCP + LFENCE` measurements.

## TLA+ / TLC2 Formal Verification (`specs/`)

All 6 positive models plus 1 intentional negative control run automatically in `.github/workflows/ci.yml`:

| Model | Verified Contract | States / Distinct / Depth | Result |
| :--- | :--- | ---: | :---: |
| `OctulipSupervisor` | `PhaseValid`, `ReaderFreezesBank`, `Backpressure` | 6,049 / 1,764 / d=33 | PASS (`exit 0`) |
| `OctulipProtocol` | `InOrderDelivery`, `DeliveryIsPrefix`, `WindowBound` | 2,355 / 853 / d=11 | PASS (`exit 0`) |
| `FractalPingPong` | `Capacity`, `NoOverRead`, `InactiveClean` | 152,800 / 29,791 / d=30 | PASS (`exit 0`) |
| `AtomicOrbitModel` | `UniquePetalOwnership`, `NoBlindIsolation` | 4,321 / 900 / d=13 | PASS (`exit 0`) |
| `HannibalBarca` | `Isolation` + `EventuallyHeals` (liveness) | 45 / 12 / d=5 | PASS (`exit 0`) |
| `ChaseLevDeque` (post-fix) | `UniqueHandover` | 1,597 / 928 / d=7 | PASS (`exit 0`) |
| `ChaseLevBuggy` (negative control) | `UniqueHandover` VIOLATED | 25 / 13 / d=5 | Caught (`exit 12`) |

## ARM64 Weak-Memory Soak (`ubuntu-24.04-arm`, Neoverse-N2)

Triggered via `.github/workflows/arm64-soak.yml` (`workflow_dispatch`). Post-fix commit **`a18c465f`** (run `52257540737`) passed **4/4 stages** on both `Release-O3` (`30s/stage`) and `TSan` (`15s/stage`):

| Stage | ARM Neoverse-N2 `Release-O3` (`30s`) | ARM Neoverse-N2 `TSan` (`15s`) |
| :--- | :--- | :--- |
| `Seqlock<Payload64>` (1W-3R) | 740.6M writes, 177.5M reads (0 torn) | 7.61M writes, 12.94M reads (0 races) |
| `SpscRing<TelemetrySample>` (1P-1C) | 289.7M msgs (`9.64 M/s`, 0 corrupt) | 16.38M msgs (0 races) |
| `ReorderBuffer<64>` (3P-1C) | 113 waves / 462,848 commits (0 out-of-order) | 37 waves / 151,552 commits (0 races) |
| `WorkStealingRuntime` (2P-4W) | 4,374 waves / 17.92M tasks, **`premature_wait_idle=0`** | 1,214 waves / 4.97M tasks, **`premature_wait_idle=0`** |

### What `a18c465f` Fixed
Earlier soak run `52256476003` caught premature quiescence in `WorkStealingRuntime::wait_idle()` under weak memory ordering (`790/5,065` waves on Neoverse-V3 `Release-O3`, `279/1,277` on Neoverse-N2 `TSan`, `2/4,433` on x86-64). Adding an `in_flight_` counter (`fetch_add(relaxed)` on submit, RAII `fetch_sub(release)` on execute, `load(acquire) == 0` in `wait_idle()`), a `seq_cst` fence, and atomic `Cell` fields in `ChaseLevDeque::steal()` drove `premature_wait_idle` to **`0`**.

## DuckDB v2.0.0 ABI & Integration Notes

* CI installs the **DuckDB** shared C API library (`libduckdb.so` + headers) into `/usr/local/lib` and `/usr/local/include` on both `amd64` and `arm64`.
* On `arm64` in `ci.yml`, DuckDB C API is treated as optional if prebuilt shared libs are unavailable; in `arm64-soak.yml`, `libduckdb.so` is required.
* Hot-path telemetry runs exclusively via `DuckDBTelemetryBridge` on an isolated single thread (`SET threads TO 1`, `duckdb_appender`), preserving deterministic ABI boundaries with `c_api/octulip_c_api.h`.
* If you explore vector similarity search in DuckDB 2.0, note that HNSW index persistence in the `vss` extension is experimental and its memory sits outside `memory_limit`; for deterministic offline CI, prefer native `array_distance` / `array_cosine_distance`.

## Reference Benchmarks

Full tables live in `README.md` (Intel Core Ultra 7 255U bare-metal, Clang 23.1.5, `-std=c++26 -O3 -march=native`):
* 16 KB `PetalSwap`: **22.7 ns p50 / 29.1 ns p99.9** (16.9× faster than `mimalloc v3.7.2` cross-core at p99.9).
* MuJoCo 4.1.0 Humanoid (50k steps): **127.1 ns p50 / 181.7 ns p99**, 19 misses >5 µs (vs. 55 for `mimalloc + moodycamel + spdlog`).
* HFT Dense LOB (`OctulipLobT<false>`): **5.44 M ord/s**, `249.1 ns` p50 / `626.2 ns` p99.9.
* HFT Sparse LOB (`OctulipLobT<true>` `Bitmap2L`): **24.19 M ord/s**, `33.4 ns` p50 / `311.6 ns` p99.9.
