# Architecture and Tulip Memory Architecture (TMA)

Octulip is organized as a **deterministic control plane** over explicit memory tiers and lock-free handoff primitives rather than a general-purpose `malloc` replacement.

## Tiered Memory Planes (`Hot` / `Cold` / `Frozen`)

| Plane | Components | Mechanism | Guarantee |
| :--- | :--- | :--- | :--- |
| **Hot** | `PinnedMemoryArena`, `OctahedralMemorySupervisor`, `PetalSlabView<T>` | `VirtualLock` / `mlock` pinned, pre-faulted arena (2,432 KB default); 64B-aligned 16 KB petals | Zero steady-state OS heap allocation; 99.61% utilization at 64B payloads |
| **Cold** | `ColdArena`, `BufferShieldArena`, `DuckDBTelemetryBridge` | Epoch/scene-scoped bump arenas with bulk `reset()`; isolated low-priority analytics thread | Never blocks or allocates on the hot execution path |
| **Frozen** | `FrozenArena` | Write-once storage transitioned to `READ_ONLY` (`VirtualProtect` / `mprotect(PROT_READ)`) | Hardware-enforced immutability for static tables, configs, and weights |

## Q3 12-Edge Octahedral Topology

The **Tulip Memory Architecture (TMA)** arranges **8 Tulip pools** into a closed **3-regular octahedral graph** ($\deg(v) = 3$, diameter $D = 3$, **12 edges** total):

* Each pool uses triple buffering with `alignas(64)` L1 cache-line isolation to eliminate false sharing and cross-core L3 contention.
* Cross-core handoffs fold overlapping linear regions into $\mathcal{O}(1)$ atomic pointer-swaps (`PetalSwap`, measured `22.7 ns` p50 vs. `512.0 ns` for `malloc + memcpy`).
* Formal liveness and unique petal ownership are modeled in `specs/AtomicOrbitModel.tla` and `specs/OctulipSupervisor.tla`.

## Lock-Free Handoff Primitives

### `SpscRing<64B>`
* Fixed-size **64-byte POD** snapshot slots (`std::atomic`-free payload) transferring hot-path telemetry, steal ratios, Sentinel isolations, and p99 latencies to the isolated DuckDB thread (`threads=1`, `duckdb_appender`).
* Measured hot-path push cost: **p50 = 31.3 ns / p99 = 38.6 ns** with zero stalls and exact backpressure accounting (`persisted + dropped == sent`).

### Word-Atomic `Seqlock<56B>`
* Cache-line-aligned single-writer, multi-reader primitive (`8 B` sequence counter + `56 B` payload = `64 B`).
* Writers increment the sequence counter to odd before updating and even on completion using release semantics; readers validate even, matching sequence words around their acquire copy to reject torn reads without locks.
* Validated on ARM64 Neoverse-N2 (`Release-O3` 30s: **740.6M writes, 177.5M reads, 0 torn reads**; `TSan` 15s: **0 data races**).

## Optional Extension Boundary

* `octulip-ext-flight-telemetry` is **OFF by default** (`OCTULIP_EXT_FLIGHT_TELEMETRY=OFF`), adding crash-safe `FlightRecorder` and POSIX `write` `CrashDumper` without modifying core hot-path invariants.
