## Summary

Describe the change and why it is needed.

## Verification Checklist

- [ ] `OCTULIP_WCET_SKIP_GATES=1 ctest --test-dir build -LE wcet --output-on-failure` passes
- [ ] Sanitizers clean (**ASan+UBSan** and **TSan**, 0 errors / 0 data races)
- [ ] **WCET gates**, **C ABI** (`c_api/octulip_c_api.h`), `memory_order_*`, `SpscRing<64B>`, and `compute_fnv1a64()` untouched (or explicitly justified below)
- [ ] **TLA+ / TLC2** models re-verified (required if concurrency, supervisor, or work-stealing code changed)
- [ ] No `// NOSONAR` suppressions added and `sonar.exclusions` not broadened
- [ ] `OCTULIP_EXT_FLIGHT_TELEMETRY=OFF` remains the default

## Notes / Benchmarks

Attach relevant `ctest`, sanitizer, or benchmark output if applicable.
