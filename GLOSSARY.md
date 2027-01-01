# Octulip Core

Deterministic userspace memory supervision, lock-free concurrency, shared-memory IPC, and zero-stall telemetry for sub-microsecond real-time systems.

## Memory Architecture

**Tulip**:
One of eight triple-buffered pools arranged on the faces of a dual cubical topology, each holding three **Petals** and exchanging ownership only with its three topological neighbors.
_Avoid_: Bucket, lane, shard

**Petal**:
A fixed, cache-line-isolated state slot inside a **Tulip** that tracks lifecycle ownership of its currently attached **Bank**.
_Avoid_: Buffer, payload, block

**Bank**:
A movable, fixed-size 16 KB payload buffer resident in the **Hot Plane** whose ownership transfers between **Petals** by pointer-swap without copying bytes.
_Avoid_: Petal, chunk, packet

**Slab**:
A typed, contiguously packed view carved inside a single **Bank** for uniform fixed-size records.
_Avoid_: Pool, arena, heap

**Hot Plane**:
The pinned, pre-faulted memory region reserved for deterministic sub-microsecond **Tulip** and **Bank** operations with zero steady-state heap allocation.
_Avoid_: Fast path heap, primary RAM

**Cold Plane**:
The isolated background memory and persistence region that drains **Telemetry Samples** off the **Hot Plane** into analytical storage without blocking producers.
_Avoid_: Disk tier, slow path

**Frozen Plane**:
The read-only memory region holding immutable snapshots and crash-safe views protected against concurrent reclamation while readers remain active.
_Avoid_: Archive, backup

**Shield**:
The bounded overflow reserve within the **Cold Plane** that absorbs temporary persistence stalls and resets automatically once all overflow missions reclaim.
_Avoid_: Fallback heap, spill buffer

**Harvest**:
The atomic handoff in which a consumer releases a processed **Petal** and swaps its **Bank** with a free neighbor **Petal** in bounded worst-case probes.
_Avoid_: Flush, drain, free

**Epoch Guard**:
The scoped synchronization gate that bounds spin-waiting and guards reclamation boundaries across **Hot Plane** and **Frozen Plane** transitions.
_Avoid_: Lock, mutex, barrier

## Telemetry & Integrity

**Telemetry Sample**:
A fixed 64-byte self-describing observation record passed from the **Hot Plane** to the **Cold Plane** under strict conservation (`persisted + dropped = sent`).
_Avoid_: Log line, metric event

**Flight Dump**:
A crash-safe, checksummed binary capture of buffered **Telemetry Samples** organized into independently verifiable chunks for partial post-mortem recovery.
_Avoid_: Core dump, trace log

**Flight-Test Console**:
The zero-dependency engineering interface that renders live **Hot Plane** latency, deadline margins, and post-mortem **Flight Dump** forensics for hardware-in-the-loop verification.
_Avoid_: Visualizer, demo dashboard, game UI

**Chaos Switchboard**:
The live fault-injection control panel that triggers real memory churn, background I/O saturation, physical disturbances, and isolated worker crashes to test determinism under stress.
_Avoid_: Simulation knobs, stress slider, mock fault

**Ghost Baseline**:
The transparent reference trajectory of a non-deterministic baseline controller overlaid onto the same physical timeline to expose divergence caused by deadline misses.
_Avoid_: Rival drone, race opponent, shadow clone

**Arrow C Data Interface Bridge**:
The zero-dependency columnar ABI boundary (`ArrowSchema`/`ArrowArray`) backed by `ReusableRamPerfStorage` that streams **Telemetry Samples** from the **Cold Plane** directly into DuckDB DataChunks with zero per-chunk heap allocations.
_Avoid_: Arrow SDK wrapper, CSV staging buffer

## Distribution & Verification

**Open-Core Boundary**:
The allowlist partition separating the public AGPL-3.0 runtime kernel from commercial vertical extensions, internal tooling, and unpublished manuscripts.
_Avoid_: Public fork, community edition
