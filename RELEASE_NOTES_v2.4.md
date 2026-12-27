# Octulip v2.4 Release Notes

## Highlights
- **IEEE Paper Source Packaging (`paper/`):** Split embedded bibliography into standalone `paper/references.bib` (30 entries, including the full 4-author RTAS 2026 entry `sullivan2026perbank`, pp. 167--179) and clean `paper/main.typ` compiling to `octulip_ieee_v24.pdf` via `typst compile --root . paper/main.typ octulip_ieee_v24.pdf`.
- **Offline Black-Box Flight Dump Reader (`octulip_flight_dump_reader`):** Standalone C++26 CLI with zero `octulip-core` runtime dependency verifying 64B `FlightDumpHeader`, `compute_fnv1a64()`, truncated tails, and bit-flips, with `CSV`, 5-table `DuckDB`, and `Parquet (ZSTD)` exports (`FlightDumpReaderIntegrity` CTest suite).
- **Unified Hub (`octulip_hub`) & Telemetry Pipeline:** Added `3d-server` / `3d` alias (`127.0.0.1:9001`), multi-build fallback path resolution (`build/`, `build_flight_on/`, `build-ext-telemetry/`), 5-table `ASOF LEFT JOIN` (`last_cargo_state`, `last_checkpoint_id`, `ms_since_state_change`), and leak-free `run_id` shadow-mode `LinUCB` evaluator (`tools/eval_linucb_shadow.py`).
- **Pre-Built Release Matrix:** Windows `x86_64` (`.zip`), Linux `x86_64` (`.tar.gz`), Linux `aarch64` (`.tar.gz`), plus `SHA256SUMS.txt`.

## Finalized Benchmark Figures (IEEE v2.4)
- **16 KB `PetalSwap` (1M iterations, cross-core):** `p50 = 22.7 ns`, `p99 = 23.6 ns`, `p99.9 = 29.1 ns`, `p99.99 = 182.3 ns` (**16.9×** faster `p99.9` vs. `mimalloc v3.7.2` cross-core `491.1 ns`).
- **DeepMind MuJoCo 4.1.0 (50k Humanoid steps):** `p50 = 127.1 ns`, `p99 = 181.7 ns` (vs. `486.2 ns`), `p99.9 = 2,665.5 ns`, `>5 µs misses = 19` (`0.04%` vs. `0.11%`), **VTune L3 Bound = `0.3%`** vs. `2.1%` (**7.0×** lower).

## Verification
- `OCTULIP_EXT_FLIGHT_TELEMETRY=OFF` remains default (zero-cost).
- Zero changes to `octulip-core` hot-path `memory_order_*`, `SpscRing<64B>`, `compute_fnv1a64()`, or `WCET` gates.
- GitHub Actions matrix: `Linux ARM64 (ON/OFF)`, `Linux (ASan+UBSan)`, `Linux (TSan)`, and `SonarCloud` Quality Gate `OK`.
