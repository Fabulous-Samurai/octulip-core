# Octulip Core Wiki

Welcome to the **Octulip Core** documentation wiki — a deterministic **C++26** systems core, userspace memory supervisor, lock-free work-stealing runtime, archetype ECS, and zero-stall DuckDB telemetry engine.

## Quick Navigation

* [[Architecture and TMA|Architecture-and-TMA]] — Hot / Cold / Frozen planes, Q3 12-edge octahedral topology, `SpscRing<64B>`, and word-atomic `Seqlock<56B>`
* [[Verification and Benchmarks|Verification-and-Benchmarks]] — TLA+/TLC2 formal verification, ARM64 Neoverse-N2 weak-memory soak (`a18c465f` fix), and DuckDB v2.0.0 ABI notes
* [[Build and Reproducibility|Build-and-Reproducibility]] — Windows Clang/MSYS2, Linux ASan/UBSan/TSan, ARM64 soak dispatch, and `octulip_hub.exe`

## Architecture Diagrams

Source diagrams live in the main repository under `docs/`:

* **Core Architecture:** `docs/architecture-dark.svg` / `docs/architecture-light.svg` (D2 source: `docs/architecture.d2`)
* **Tiered Memory Planes:** `docs/tiered_memory-dark.svg` / `docs/tiered_memory-light.svg` (D2 source: `docs/tiered_memory.d2`)
* **HFT LOB Policy Gate:** `docs/lob_decision-dark.svg` / `docs/lob_decision-light.svg` (D2 source: `docs/lob_decision.d2`)

## Key Links

* [CI Workflows](https://github.com/Fabulous-Samurai/octulip/actions/workflows/ci.yml)
* [SonarCloud Quality Gate (`octulip-core`)](https://sonarcloud.io/summary/new_code?id=Fabulous-Samurai_octulip-core)
* Primary Docs: `README.md`, `CONTRIBUTING.md`, `SECURITY.md`, `docs/DETERMINISM.md`, `docs/FORMAL_VERIFICATION.md`, `docs/RT_GUARD.md`
