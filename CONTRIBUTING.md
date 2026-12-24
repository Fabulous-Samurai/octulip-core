# Contributing to Octulip Core

Thank you for considering contributing to **Octulip Core**!

## Contributor License Agreement (CLA)

Before submitting a Pull Request, please read the [Contributor License Agreement](CLA.md). Every PR must explicitly confirm agreement by including the following statement in the PR description:

> `I have read and agree to the CLA in CLA.md.`

Contributions without this confirmation cannot be merged.

## Repository Scope

- **Core library:** `include/`, `c_api/`, `core/`, `ecs/`, `protocol/`, `runtime/`, `security/`, `simd/`, `storage/`, `supervisor/`
- **`examples/`:** Minimal integration demos and Tracy E2E profiling examples.
- **`benchmarks/`:** Reproducible latency/throughput harnesses and sector comparisons.
- **`specs/`:** TLA+ / TLC2 formal verification models (`.tla` and `.cfg`).

## Building & Running Tests

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

To skip strict bare-metal WCET latency gates on noisy or virtualized machines:

```bash
ctest --test-dir build -LE wcet --output-on-failure
```

## Pull Request Guidelines

1. Keep changes minimal, focused, and compliant with C++26 zero-UB concurrency rules.
2. Ensure all relevant tests pass (`ctest --output-on-failure`).
3. Include the CLA agreement statement in your PR description.
