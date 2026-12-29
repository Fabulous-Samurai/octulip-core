#import "@preview/charged-ieee:0.1.4": ieee
#import "@preview/ctheorems:1.1.3": thmbox, thmproof, thmrules
#import "@preview/cetz:0.5.0"
#import "@preview/fletcher:0.5.8" as fl
#import "@preview/lilaq:0.6.0" as lq
#import "@preview/codly:1.3.0": codly, codly-init
#import "@preview/zero:0.6.1": num, ztable

#show: ieee.with(
  title: [
    Octulip Core v2.4.1: A Determinism-First Userspace Memory Supervisor
    and Runtime Engine via Lock-Free Octahedral Petal Pointer-Swapping
  ],
  authors: (
    (
      name: "Efe Sevil",
      department: "Department of Computer Engineering",
      organization: "Eskişehir Osmangazi University",
      city: "Eskişehir",
      country: "Türkiye",
    ),
    (
      name: "Nihat Adar",
      department: "Department of Computer Engineering",
      organization: "Eskişehir Osmangazi University",
      city: "Eskişehir",
      country: "Türkiye",
    ),
  ),
  abstract: [
    Sub-microsecond userspace systems---including closed-loop robotic control, limit order book (LOB) matching engines, and high-rate telemetry pipelines---suffer severe tail-latency degradation from operating system (OS) scheduler preemption, page faults, allocator lock contention, and cache-line false sharing. Conventional ring buffers and slab allocators mitigate individual bottlenecks, yet transferring multi-kilobyte payloads across concurrent pipeline stages still incurs costly `memcpy` operations or centralized synchronization locks. This paper presents *Octulip Core v2.4.1*, a C++26 userspace memory supervisor and runtime engine built around the Octahedral Tulip Memory Architecture (TMA). Eight topological pools occupy the eight faces of a regular octahedron, inducing the dual 3-regular cubical adjacency graph $G = (V, E) approx Q_3$ ($|V|=8$, $Delta=3$, diameter $D=3$). Each pool is organized as a triple-buffered Tulip of three cache-line-isolated petals (24 petals total) inside a single `VirtualLock`/`mlock`-pinned arena (2432 KB default, zero steady-state heap allocation), and inter-pool transfers execute bounded $cal(O)(1)$ pointer-swaps rather than payload copies. On an Intel Core Ultra 7 255U (Arrow Lake-U), Octulip achieves 22.7 ns p50 (23.6 ns p99, 29.1 ns p99.9, 182.3 ns p99.99) 16 KB PetalSwap handoffs---16.9x lower p99.9 latency than `mimalloc v3.7.2` cross-core (29.1 ns vs. 491.1 ns)---alongside 31.3 ns p50 (38.6 ns p99) DuckDB telemetry pushes, 9.95M tasks/s work-stealing dispatch, 1,806M entities/s SIMD throughput, 7.0x lower L3 Bound (0.3% vs. 2.1%) under Intel VTune TMAM, 38 machine-checked Lean 4 core theorems (`0 sorry`), and 14/14 green dual-repo CI across x86-64 and ARM64.
  ],
  index-terms: (
    "Deterministic Userspace Runtime",
    "Lock-Free Memory Supervisor",
    "Pointer-Swapping",
    "Triple Buffering",
    "Formal Verification",
    "TLA+",
    "Intel VTune TMAM",
    "Work-Stealing",
    "ARM64",
    "FNV-1a",
  ),
  bibliography: bibliography("references.bib"),
)

#show: thmrules
#show: codly-init
#codly(languages: (
  tla: (name: "TLA+", color: rgb("#2b6cb0")),
  asm: (name: "x86-64 objdump", color: rgb("#2f855a")),
))

#let definition = thmbox("definition", "Definition", inset: (x: 0.55em, y: 0.45em), fill: luma(246), stroke: (left: 1.8pt + rgb("#1f3a5f")))
#let lemma = thmbox("lemma", "Lemma", inset: (x: 0.55em, y: 0.45em), fill: luma(246), stroke: (left: 1.8pt + rgb("#1f3a5f")))
#let theorem = thmbox("theorem", "Theorem", inset: (x: 0.55em, y: 0.45em), fill: luma(246), stroke: (left: 1.8pt + rgb("#1f3a5f")))
#let proof = thmproof("proof", "Proof")

= Introduction
Modern multi-core processors sustain gigahertz instruction throughput, yet userspace runtimes targeting deterministic sub-microsecond latency routinely experience microsecond-to-millisecond tail spikes @dean2013tail. Four systemic root causes dominate these stalls: (1) dynamic OS heap allocations (`malloc`/`new`) inducing global lock contention or minor/major page faults; (2) cache-line ping-ponging (false sharing) across producer, consumer, and harvester metadata; (3) payload copying (`memcpy`) when passing 16 KB--64 KB banks across concurrent pipeline stages; and (4) involuntary preemption from blocking primitives (`std::mutex`, `sleep_for`, or kernel yields) @reghenzani2019preempt.

Architectural genesis traces from spherical pendentives (*pandantif*), which preserve structural continuity along $+z$ while distributing vault loads across supporting piers. Mapping that geometric continuity to memory supervision yields a zero-copy $+z$ pointer-swap across eight pools occupying the eight faces of a regular octahedron. By polyhedral duality, the adjacency relation between faces induces the dual 3-regular cubical graph $Q_3 = (V, E)$ with $|V|=8$, degree $Delta=3$, and diameter $D=3$. Because every pool communicates exclusively with three fixed topological neighbors, coherence traffic and lock-free search depth remain strictly bounded independent of workload scale.

This paper makes four core contributions:
+ *Octahedral Petal Pointer-Swapping (TMA):* A lock-free 7-state atomic finite-state machine (FSM) over 8 triple-buffered pools (24 cache-line-isolated petals) that replaces inter-pool payload copies with bounded $cal(O)(1)$ pointer-swaps across 3 topological neighbors inside a single pinned arena.
+ *Tiered Hot/Cold/Frozen Memory Planes, SHM IPC & Crash Integrity:* `PinnedMemoryArena` (2432 KB), `PetalSlabView<T>` (0.82 ns/item, 99.61% spatial utilization), `EpochGuard` (`OCTULIP_CPU_PAUSE()` with ARM64 `yield` fallback), cross-process shared-memory IPC (`ShmArena`, `ShmSeqlockChannel`, `ShmSpscChannel`), a 64B POD `SpscRing` draining into an isolated cold-core DuckDB appender, and a signal-safe `FNV-1a64` chunked-v2 `CrashDumper` supporting partial crash recovery.
+ *Formal & Cross-Architecture Verification:* Seven TLC2-checked TLA+ specifications (`AtomicOrbitModel.tla` through `ChaseLevBuggy` negative control) *plus* 9 pure-stdlib Lean 4 core proof modules (38 theorems, `0 sorry`/`axiom`), ARM64 Neoverse-N2 weak-memory soak validation (`premature_wait_idle: 790 -> 0`), and 14/14 green dual-repo CI (`octulip` & `octulip-core`).
+ *Empirical & Hardware PMU Evaluation:* Cycle-accurate (`RDTSCP+LFENCE`) WCET gates, Intel ITT-scoped VTune TMAM profiling (7.0x L3 Bound reduction), and closed-loop `MuJoCo 4.1.0` and `HFT LOB` evaluation workloads.

= Background and Related Work
== Real-Time Memory and Hardware Regulators
Predictable multicore memory behavior has been studied extensively through hardware and OS-level isolation, including per-bank bandwidth regulation @sullivan2026perbank, DRAM bank-aware page allocation in PALLOC @yun2014palloc, and memory bandwidth reservation in MemGuard @yun2013memguard. Bounded real-time allocators such as TLSF @masmano2004tlsf minimize worst-case fragmentation and allocation latency, whereas general-purpose and message-passing allocators---including `mimalloc` @leijen2019mimalloc, `snmalloc` @lietar2019snmalloc, Hoard @berger2000hoard, and Mesh #cite(<powers2019mesh>)---optimize multi-threaded throughput or heap compaction. Unlike general allocators that still require explicit cross-stage data copies or allocator round-trips, Octulip TMA fuses pre-faulted bank residency with $cal(O)(1)$ topological pointer-swapping.

== Weak-Memory Work-Stealing and Concurrent Queues
Chase-Lev work-stealing deques @chase2005dynamic and theoretical scheduling bounds @blumofe1999scheduling require careful memory ordering fences under relaxed hardware memory models @le2013correct. Lock-free and wait-free queue designs---such as Michael-Scott @michael1996simple, Kogan-Petrank @kogan2011waitfree, B-Queue @wang2013bqueue, Vyukov's bounded MPMC queue @vyukov2011mpmc, and Herlihy's universal methodology #cite(<herlihy1993methodology>)---establish non-blocking progress guarantees but do not eliminate payload copy costs for multi-kilobyte banks. Likewise, lock-free snapshot broadcasting via seqlocks must reconcile payload accesses with language-level memory models @boehm2012seqlocks, while repairing C/C++11 sequential-consistency semantics across weak architectures remains nontrivial @lahav2017repairing. Octulip pairs `std::atomic_ref` and word-wise atomic synchronization boundaries with hardware-checked `aarch64` and x86-64 sanitizer suites.

== Low-Latency Logging, Data-Oriented Design, and Analytics
Single-ring mechanical sympathy in the LMAX Disruptor @thompson2011disruptor and nanosecond-scale binary logging in NanoLog @yang2018nanolog demonstrate that decoupling hot-path formatting from cold-path persistence eliminates I/O jitter. Embedded columnar engines such as DuckDB @raasveldt2019duckdb enable zero-parse analytical ingestion off the hot path, while data-oriented layout principles @acton2014dod @mertens2024flecs guide our 64-byte POD structures and SIMD-friendly `SoA` views. In robotics middleware such as ROS 2 @macenski2022ros2, end-to-end processing-chain response times depend tightly on executor scheduling and variance @casini2019ros2 @blass2021ros2, motivating zero-copy cross-process lifetime designs @ishikawaaso2026ipcsharedptr.

== Formal Model Checking of Concurrent Runtimes
TLA+ @lamport2002specifying checked by the TLC explicit-state model checker @yu1999model has proven effective in uncovering subtle concurrency defects in production distributed and storage systems @newcombe2015aws. Complementary stateless model checkers such as GenMC @kokologiannakis2021genmc with optimal dynamic partial order reduction @kokologiannakis2022trust and relation-based bounded model checkers @gavrilenko2019bmc explore C/C++ weak-memory executions directly against axiomatic models @alglave2014herding. For transition systems, symbolic TLA+ checking @konnov2019apalache and automated-plus-interactive frameworks such as Veil @pirlea2025veil bridge finite exploration and deductive proofs. In this work, we verify protocol state spaces with TLC across seven TLA+ specifications, prove 38 invariants in Lean 4, and provide three standalone GenMC RC11 drivers (`verify/genmc_*.cpp`) wired into `.github/workflows/genmc.yml`.

= Formal System Model and Analytical Bounds

#definition[
  ($Q_3$ Dual-Octahedral Graph). Let $G = (V, E) approx Q_3$ be the 3-regular cubical graph dual to the regular octahedron, with $|V| = 8$ pools, uniform vertex degree $Delta = 3$, and graph diameter $D = 3$. Each vertex $p in V$ corresponds to a triple-buffered Tulip of three cache-line-isolated petals $[b_(p,0), b_(p,1), b_(p,2)]$, where each petal owns an aligned 16 KB bank pointer $pi_(p,k)$ and a 64-byte aligned atomic state word $s_(p,k) in {0, dots, 6}$.
]

#theorem[
  (Bounded CAS & Coherence Invalidation Degree). Each `release_harvest_slot` handoff probes at most $3 times 3 = 9$ neighbor petal slots in $cal(O)(1)$ worst-case time, bounding MESI coherence invalidation scope by $Delta = 3$.
]
#proof[
  Let $N(p) = {q in V : (p, q) in E}$ denote the adjacency neighborhood of pool $p in V$ in the dual cubical graph $Q_3$. Because $Q_3$ is 3-regular, $|N(p)| = Delta = 3$ for every pool $p$. Each neighbor $q in N(p)$ contains exactly 3 petals indexed by $k in {0, 1, 2}$. During `release_harvest_slot`, the harvester transitions its local petal from state `5` (Locking) to state `6` (Swapping) and iterates over $q in N(p)$ and $k in {0, 1, 2}$ issuing at most one `compare_exchange_strong` per candidate slot to acquire a `Free` (`0`) target petal. Hence the probe count is bounded by
  $ P_"max" = sum_(q in N(p)) 3 = 3 times Delta = 9 = cal(O)(1). $
  Upon acquiring a target slot $(q^*, k^*)$, only the two 8-byte atomic bank pointers `tulip.petals[j]` and `neighbor.petals[k*]` are exchanged via explicit acquire/release atomic stores (with neighbor lookup computed directly via the $Q_3$ XOR isomorphism `q = p ^ (1u << e)`), leaving the 16 KB bank payload untouched in physical RAM. Consequently, MESI Read-For-Ownership (RFO) coherence invalidations are strictly confined to the 64-byte state cache lines of $p$ and at most $Delta = 3$ topological neighbors, avoiding $cal(O)(B)$ cache-line thrashing across the $B = 16384$-byte payload.
]

#lemma[
  (`PetalSlabView<T>` Spatial Utilization). For a 16 KB bank ($B = 16384$ bytes) carrying a 64-byte metadata header and contiguously packed elements of type `T` with alignment padding $p_"pad" < "alignof"(T)$, spatial utilization satisfies
  $ eta = (B - 64 - p_"pad") / B \ approx 99.61\%. $
]

#theorem[
  (Pinned Hot-Path Cycle WCET Bound). Under physical-core pinning, `VirtualLock`/`mlock` pre-faulted residency, and `OCTULIP_CPU_PAUSE()` spin backoff, the hot-path cycle worst-case execution time $C_"WCET"$ satisfies
  $ C_"WCET" = C_"exec" + delta_"PF" dot 1_"PF" \ + delta_"DRAM" dot 1_"DRAM" + C_"fence" $
  with $1_"PF" = 0$ and zero involuntary blocking syscalls. On Arrow Lake-U, the analytical ceiling ($approx 185$ ns) tightly bounds empirical 16 KB PetalSwap p99.99 latency ($182.3$ ns).
]
#proof[
  Let $1_"PF" in {0, 1}$ and $1_"DRAM" in {0, 1}$ be indicator variables for minor/major page faults and off-chip DRAM misses, with penalty latencies $delta_"PF" tilde 10^3$--$10^5$ ns and $delta_"DRAM" tilde 60$--$100$ ns. During initialization, `PinnedMemoryArena` touches every 4 KB page of the 2432 KB arena and locks the mapping via `VirtualLock` (Windows) or `mlock` (Linux), guaranteeing $1_"PF" = 0$ throughout steady-state execution. Pinning hot workers to isolated physical P-cores excludes OS thread migration and Core 0 DPC interference, while `OCTULIP_CPU_PAUSE()` (`_mm_pause` on x86-64, `yield` on ARM64) avoids kernel scheduler traps. Because the active working set (24 petals $times$ 16 KB = 384 KB hot slice plus metadata) fits inside L2/LLC, $1_"DRAM" = 0$ over steady-state cycles, reducing $C_"WCET"$ to deterministic instruction execution $C_"exec"$ plus bounded acquire/release synchronization $C_"fence"$.
]

#theorem[
  (Network Calculus Zero-Stall `SpscRing` Sizing). Under a leaky-bucket arrival curve $alpha(t) = sigma + rho t$ and a cold-core DuckDB flush service curve $beta(t) = R dot [t - T_"stall,max"]^+$ with maximum stall latency $T_"stall,max" = 200 space mu"s"$ @leboudec2001network, the maximum backlog is $Q_"max" = sup_(t >= 0) { alpha(t) - beta(t) }$. Provided $R >= rho$, zero-stall, zero-drop buffering requires a ring capacity of at least
  $ K_"min" = ceil(sigma + rho T_"stall,max"). $
]
#proof[
  By deterministic Network Calculus @leboudec2001network, the vertical deviation between $alpha(t)$ and $beta(t)$ peaks at $t = T_"stall,max"$, where $beta(T_"stall,max") = 0$ and cumulative arrivals reach $alpha(T_"stall,max") = sigma + rho T_"stall,max"$. For $t > T_"stall,max"$, $R >= rho$ ensures $alpha(t) - beta(t)$ is non-increasing, so $Q_"max" = sigma + rho T_"stall,max"$. Choosing a power-of-two ring capacity $K >= K_"min"$ guarantees that hot-path `try_push` never blocks and never drops samples during cold-core flushes, preserving exact conservation $"persisted" + "dropped" = "sent"$.
]

#figure(
  placement: top,
  scope: "parent",
  cetz.canvas(length: 0.95cm, {
    import cetz.draw: *
    rect((0, 0), (4.2, 2.0), radius: 0.12, fill: luma(248), stroke: 0.8pt + rgb("#1f3a5f"))
    content((2.1, 1.45), text(size: 8.5pt, weight: "bold", fill: rgb("#1f3a5f"))[1. Pendentive ($+z$)])
    content((2.1, 0.72), text(size: 7.5pt)[Spherical load continuity \ Zero-copy vertical handoff])

    line((4.3, 1.0), (5.2, 1.0), stroke: 1.0pt + rgb("#1f3a5f"), mark: (end: ">"))

    rect((5.3, 0), (10.1, 2.0), radius: 0.12, fill: luma(248), stroke: 0.8pt + rgb("#1f3a5f"))
    content((7.7, 1.45), text(size: 8.5pt, weight: "bold", fill: rgb("#1f3a5f"))[2. Octahedral Pools ($|V|=8$)])
    content((7.7, 0.72), text(size: 7.5pt)[8 faces $arrow.r$ 8 Tulip pools \ 3 petals/pool (24 petals total)])

    line((10.2, 1.0), (11.1, 1.0), stroke: 1.0pt + rgb("#1f3a5f"), mark: (end: ">"))

    rect((11.2, 0), (16.4, 2.0), radius: 0.12, fill: luma(248), stroke: 0.8pt + rgb("#1f3a5f"))
    content((13.8, 1.45), text(size: 8.5pt, weight: "bold", fill: rgb("#1f3a5f"))[3. Dual Cubical Graph $Q_3$])
    content((13.8, 0.72), text(size: 7.5pt)[3-regular ($Delta=3$, $D=3$) \ Bounded $<=9$ CAS, $cal(O)(1)$ XOR ptr swap])
  }),
  caption: [Architectural genesis from pendentive $+z$ structural continuity to the 8-face octahedral pool layout and its dual 3-regular cubical adjacency graph $Q_3$.],
)

#figure(
  placement: top,
  scope: "parent",
  fl.diagram(
    spacing: (1.15cm, 1.1cm),
    node-stroke: 0.75pt + rgb("#1f3a5f"),
    node-fill: luma(248),
    edge-stroke: 0.75pt + luma(60),
    fl.node((0, 0), text(size: 7.5pt)[*0: Free*], name: <s0>),
    fl.node((1, 0), text(size: 7.5pt)[*1: Writing*], name: <s1>),
    fl.node((2, 0), text(size: 7.5pt)[*2: Ready*], name: <s2>),
    fl.node((3, 0), text(size: 7.5pt)[*3: Reading*], name: <s3>),
    fl.node((4, 0), text(size: 7.5pt)[*4: Harvested*], name: <s4>),
    fl.node((5, 0), text(size: 7.5pt)[*5: Locking*], name: <s5>),
    fl.node((6, 0), text(size: 7.5pt)[*6: Swap*], name: <s6>),
    fl.edge(<s0>, <s1>, text(size: 6.2pt)[`grant_feed`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s1>, <s2>, text(size: 6.2pt)[`commit_feed`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s2>, <s3>, text(size: 6.2pt)[`grant_grain`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s3>, <s4>, text(size: 6.2pt)[`commit_grain`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s4>, <s5>, text(size: 6.2pt)[`grant_harv`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s5>, <s6>, text(size: 6.2pt)[`<=9 CAS`], "->", label-sep: 5pt, label-side: left),
    fl.edge(<s6>, <s0>, text(size: 6.5pt)[`O(1) ptr swap -> Free / Neighbor Ready`], "->", bend: -28deg, label-sep: 4pt),
  ),
  caption: [Lock-free 7-state petal FSM enforced by `OctulipSupervisor` and bounded neighbor pointer-swapping.],
)

= Octulip Architecture and Tiered Memory Planes
Octulip Core v2.4.1 separates latency-critical execution from analytical telemetry and crash forensics through three explicit memory planes: Hot, Cold, and Frozen.

== Pinned Arena and `PetalSlabView<T>`
At startup, `PinnedMemoryArena` reserves and locks a contiguous 2432 KB arena (`VirtualLock` with working-set expansion on Windows; `mmap` + `mlock` on Linux), pre-faulting every page so steady-state execution incurs zero heap allocations and zero page faults. Each of the 8 pools owns a 128-byte aligned Tulip header and three 16 KB petals whose atomic state registers occupy distinct 64-byte cache lines to eliminate false sharing. For small structured records (64B--256B), `PetalSlabView<T>` overlays a typed, zero-overhead slab view onto a 16 KB petal bank, delivering 0.82 ns/item access at 99.61% spatial utilization (Lemma 1).

#figure(
  cetz.canvas(length: 0.72cm, {
    import cetz.draw: *
    rect((0, 0), (10.5, 1.5), radius: 0.08, fill: rgb("#ebf4ff"), stroke: 0.8pt + rgb("#1f3a5f"))
    content((5.25, 1.05), text(size: 7.5pt, weight: "bold", fill: rgb("#1f3a5f"))[Hot Plane: 8 Tulips $times$ 3 Petals = 24 Petals (384 KB Active)])
    content((5.25, 0.45), text(size: 6.8pt)[16 KB Banks + 64B Isolated State Lines + `PetalSlabView<T>` (99.61% util.)])

    rect((0, -1.8), (10.5, -0.3), radius: 0.08, fill: rgb("#f0fff4"), stroke: 0.8pt + rgb("#2f855a"))
    content((5.25, -0.75), text(size: 7.5pt, weight: "bold", fill: rgb("#2f855a"))[Cold Plane: Lock-Free `SpscRing` $arrow.r$ Isolated E-Core DuckDB])
    content((5.25, -1.35), text(size: 6.8pt)[64B POD Records ($K_"min"=32$) | Zero-Stall Telemetry Drain])

    rect((0, -3.6), (10.5, -2.1), radius: 0.08, fill: rgb("#fff5f5"), stroke: 0.8pt + rgb("#c53030"))
    content((5.25, -2.55), text(size: 7.5pt, weight: "bold", fill: rgb("#c53030"))[Frozen Plane: Signal-Safe `CrashDumper` Forensic Header])
    content((5.25, -3.15), text(size: 6.8pt)[64B Binary Header + `FNV-1a64` Checksum | Zero Heap Calls])
  }),
  caption: [Tiered Hot, Cold, and Frozen memory layout inside the 2432 KB `PinnedMemoryArena`.],
)

== Topology-Aware Pinning, `RT Guard`, and Cold-Core DuckDB Telemetry
On hybrid processors (such as Intel Arrow Lake-U P-core/E-core topologies), Octulip enumerates physical cores, excludes Core 0 to avoid OS DPC/ISR jitter, pins hot simulation and matching workers to dedicated P-cores, and isolates cold-path telemetry flushing onto an E-core. `EpochGuard` replaces blocking locks with `OCTULIP_CPU_PAUSE()` backoff (`_mm_pause` on x86-64; `yield` on ARM64). Hot-path timing is audited by `RT Guard` using serialized `RDTSCP+LFENCE` cycle counters paired with `SentinelTCell` anomaly isolation. Telemetry records are pushed as atomic-member-free 64-byte POD structs across a lock-free `SpscRing` (`std::atomic_ref`) into a single-threaded DuckDB @raasveldt2019duckdb appender with exact drop accounting (`persisted + dropped = sent`). In the Frozen plane, `CrashDumper` writes a 64-byte signal-safe binary header authenticated by an `FNV-1a64` checksum without invoking non-async-signal-safe heap routines.

== Large-Payload (`>16 KB`) Multi-Bank Chaining Design
For payloads exceeding the 16 KB petal granularity, Octulip avoids falling back to OS heap allocations by chaining consecutive petals across a pool's reserved bank descriptors using an intrusive 8-byte `next_bank_id` slot in the 64-byte metadata header. This preserves zero-copy $cal(O)(1)$ handoff semantics for the chain head while maintaining compile-time bounded arena capacity.

= Formal Verification and Cross-Architecture Contracts
To ensure that lock-free pointer-swapping and work-stealing never violate memory safety or liveness under interleaving, we modeled the core protocols in TLA+ @lamport2002specifying and checked seven specifications with TLC2 @yu1999model (Table I), including the intentional `ChaseLevBuggy` negative control (25 states / 13 distinct / depth 5, refuted on `UniqueHandover`).

#figure(
  table(
    columns: (auto, 1fr, auto, auto),
    align: (left, left, right, center),
    [*TLA+ Specification*], [*Verified Contract*], [*States / d*], [*TLC2*],
    [`OctulipSupervisor`], [`PhaseValid`, `ReaderFreezesBank`], [6,049 / 33], [Pass],
    [`OctulipProtocol`], [`InOrderDelivery`, `WindowBound`], [2,355 / 11], [Pass],
    [`FractalPingPong`], [`Capacity`, `InactiveClean`], [152,800 / 30], [Pass],
    [`AtomicOrbitModel`], [`UniquePetalOwnership`, `NoBlindIsolation`], [4,321 / 13], [Pass],
    [`HannibalBarca`], [`Isolation`, `EventuallyHeals`], [45 / 5], [Pass],
    [`ChaseLevDeque`], [`UniqueHandover` (post-fix)], [1,597 / 7], [Pass],
    [`ChaseLevBuggy`], [`UniqueHandover` control], [25 / 5], [Refuted],
  ),
  caption: [TLC2 formal verification summary across all seven TLA+ specifications in `specs/` (automated in `ci.yml`).],
)

Complementing finite-state TLC2 model checking, we proved 38 core invariants across 9 pure-stdlib Lean 4 (`v4.37.1`) modules under `verify/lean4/OctulipCore/` with zero external dependencies and `0 sorry`/`axiom`/`admit` (`lake build`, 23/23 jobs clean; Table II).

#figure(
  table(
    columns: (auto, auto, 1fr),
    align: (left, center, left),
    [*Lean 4 Module*], [*Thms*], [*Machine-Checked Property*],
    [`Topology.lean`], [6], [$Q_3$ symmetry, 3-regularity, XOR isomorphism, $D <= 3$, $<= 9$ CAS],
    [`Supervisor.lean`], [5], [Pointer-owned commit safety + pool-only counterexample],
    [`TieredMemory.lean`], [3], [Conservation + shield reset; `FrozenArena` zero-UAF],
    [`ReorderBuffer.lean`], [3], [Post-CAS stale rejection, eviction, in-order prefix],
    [`SpscTheorem.lean`], [3], [Theorem 3 `spsc_zero_drop`, $K=64$, $K_"min"=32$],
    [`ChaseLev.lean`], [5], [Last-element `pop()` win/lose CAS + buggy phantom slot],
    [`Seqlock.lean`], [4], [Even/odd monotonicity, zero torn reads (56B / 7 words)],
    [`HardenedCodec.lean`], [5], [CTR injectivity, `128->64` XOR fold (`byte 40`), `flags`],
    [`ShmIpc.lean`], [4], [`layoutHash`/`ready` check, slot bounds, SPSC occupancy],
    [*Total*], [*38*], [*All 9 modules verified (`0 sorry`, `0 axiom`)*],
  ),
  caption: [Lean 4 (`v4.37.1`) machine-checked core proofs in `verify/lean4/`.],
)

Alongside TLC2 and Lean 4, the repository includes three standalone, `global_ctors`-free GenMC RC11 stateless model-checking drivers targeting `genmc -rc11` (pinned to `v0.20.0`) via path-filtered `push`/`pull_request` and `workflow_dispatch` triggers in `.github/workflows/genmc.yml`: `verify/genmc_seqlock.cpp` (a 7-word / 56B single-64B-cache-line model mirroring production `Seqlock<T>` in `include/telemetry/seqlock.hpp`), `verify/genmc_spsc.cpp` (a 64B-slot `SpscRing`), and `verify/genmc_chase_lev.cpp` (last-element `pop()` and `seq_cst`-fenced `steal()`). No Dat3M execution result is claimed in Table III.

The core safety invariant verified on `AtomicOrbitModel.tla` guarantees that every swapping harvester retains a valid neighbor candidate without blind isolation:

#block(breakable: false)[
```tla
NoBlindIsolation ==
  \A p \in Pools, k \in Petals :
    state[p][k] = SWAP => \E q \in Neighbors(p), j \in Petals :
      state[q][j] \in {FREE, READY}
```
]

Inspection of the compiled x86-64 machine code under GCC 16.2.0 `-O3` confirms that `release_harvest_slot` emits zero `callq` instructions and zero `memcpy` calls, executing a 128-byte Tulip stride shift, a single `lock cmpxchg`, and an $cal(O)(1)$ register pointer swap:

```asm
; GCC 16.2.0 -O3: release_harvest_slot (zero callq / memcpy)
shl  r10, 0x7          ; pool_id * 128B Tulip stride
lock cmpxchg [r9], ebx ; atomic petal state 5 -> 6
mov  rsi, [r8+rcx*8]   ; load target neighbor bank ptr
mov  [r8+rax*8], rsi   ; O(1) zero-copy pointer swap
```

Across both repositories (`Fabulous-Samurai/octulip` private monorepo and `Fabulous-Samurai/octulip-core` public open-core), continuous integration enforces 14/14 green checks spanning Linux `ASan+UBSan`, Linux `TSan`, native ARM64 (`aarch64`) `FlightTelemetry OFF/ON`, TLC2, Lean 4, `install-smoke`, SonarCloud, and CodeQL (Table III). Additionally, an ARM64 Neoverse-N2 weak-memory soak workflow (`arm64-soak.yml`, run `52257540737`) exposed and verified the fix for premature quiescence in `WorkStealingRuntime::wait_idle()` (`790/5,065 -> 0` waves via `in_flight_` tracking + `seq_cst` fence in `ChaseLevDeque::steal()`).

#figure(
  table(
    columns: (auto, auto, 1fr),
    align: (left, center, left),
    [*CI / Soak Lane*], [*Status*], [*Verification Scope*],
    [Linux `ASan+UBSan`], [Pass], [Leak/UB-clean `ctest -LE wcet`],
    [Linux `TSan`], [Pass], [Zero data races (`second_deadlock_stack=1`)],
    [ARM64 `OFF / ON`], [Pass], [Native `aarch64` `FlightTelemetry` matrix],
    [ARM64 Soak (N2)], [4/4 Pass], [`30s` O3 + `15s` TSan (`premature_wait_idle=0`)],
    [TLC2 + Lean 4], [Pass], [7 TLA+ models + 9 Lean 4 modules (38 thms)],
    [`install-smoke`], [Pass], [`find_package(Octulip)` header compile],
    [SonarCloud / CodeQL], [Pass], [Coverage + static/security gates (14/14)],
  ),
  caption: [Dual-repo CI, formal verification, and ARM64 weak-memory soak matrix.],
)

= Empirical Evaluation
All empirical benchmarks were executed on an Intel Core Ultra 7 255U (Arrow Lake-U) running Release builds with physical-core pinning and serialized `RDTSCP+LFENCE` timing.

== 1M-Iteration Cross-Core Industry Comparison
We benchmarked Octulip's 16 KB `PetalSwap` handoff, `SpscRing` DuckDB push, Chase-Lev work-stealing dispatcher, and SIMD `NormalizeVec3SOA` kernel over $10^6$ iterations against widely deployed industry baselines: `mimalloc v3.7.2` @leijen2019mimalloc, `moodycamel::ConcurrentQueue v1.0.5`, and `spdlog v1.17.0`. As shown in Table IV, Octulip's 16 KB `PetalSwap` achieves 22.7 ns p50, 23.6 ns p99, 29.1 ns p99.9, and 182.3 ns p99.99 (validating Theorem 2's 185.0 ns analytical WCET ceiling), delivering a 16.9x reduction in p99.9 tail latency over `mimalloc v3.7.2` cross-core (29.1 ns vs. 491.1 ns; p50 92.5 ns, p99 379.3 ns, p99.99 5,217.6 ns). Cold-plane DuckDB telemetry pushes complete in 31.3 ns p50 (38.6 ns p99) with zero stalls. Validating Theorem 3, at an arrival rate of $rho = 36.5$ kSteps/s and maximum flush stall $T_"stall,max" = 200 space mu"s"$, a ring size of $K_"min" = 32$ slots absorbs bursts with zero dropped samples.

#figure(
  ztable(
    columns: (1fr, auto, auto, auto, auto),
    format: (none, auto, auto, auto, none),
    [*Workload / Baseline*], [*p50*], [*p99*], [*p99.9*], [*p99.99 / Rate*],
    [Octulip TMA PetalSwap], [22.7], [23.6], [29.1], [182.3 ns (16.9x)],
    [`mimalloc v3.7.2` (X-Core)], [92.5], [379.3], [491.1], [5217.6 ns],
    [DuckDB `SpscRing` Push], [31.3], [38.6], [--], [0 stalls ($K_"min"=32$)],
    [Work-Stealing ($10^6$)], [--], [--], [--], [9.95M tasks/s],
    [SIMD `NormalizeVec3SOA`], [--], [--], [--], [1,806M ent./s],
  ),
  caption: [1M-iteration cross-core 16 KB handoff and throughput comparison (ns) on Intel Core Ultra 7 255U (Arrow Lake-U).],
)

== v2.4.0 Core A/B Micro-Optimizations
Four targeted cache-line and branch-free micro-optimizations validated via paired A/B benchmarks on Arrow Lake-U (`clang++ -std=c++26 -O3`, Table V) further widen cross-core throughput while preserving every Lean 4 invariant above:

#figure(
  table(
    columns: (1.25fr, auto, 1.35fr),
    align: (left, right, left),
    [*Optimization*], [*Gain*], [*Mechanism*],
    [`Seqlock<56B>` 64B line], [10.4--14.0x R], [Single line (`retry 92%->25%`)],
    [Pow2 bitmask dispatch], [4.69--5.13x], [`ticket & mask` vs. `idx % n`],
    [`BoundedMpmcRing` 64B], [1.37--1.50x], [`alignas(64)` cell padding],
    [`Q3` XOR neighbor], [17.0--17.5%], [`p ^ (1 << e)` vs. table lookup],
  ),
  caption: [Adopted v2.4.0 A/B micro-optimizations (writer gain on `Seqlock`: +18.5--28.8%; verified under WSL2 TSan).],
)

== Closed-Loop DeepMind MuJoCo 4.1.0 & Intel VTune TMAM
To evaluate realistic physics-control determinism, we coupled Octulip with DeepMind `MuJoCo 4.1.0` @todorov2012mujoco running 50,000 closed-loop Humanoid steps and profiled the hot region using Intel ITT-scoped VTune Top-Down Microarchitecture Analysis Method (TMAM) @yasin2014topdown. Table VI reports the exact closed-loop metrics: Octulip achieves 127.1 ns p50, 181.7 ns p99 (vs. 486.2 ns industry best), 2,665.5 ns p99.9, and 19 `>5 us` misses (0.04% vs. 0.11%), while reducing Intel VTune TMAM L3 Bound stalls from 2.1% to 0.3% (7.0x lower).

#figure(
  ztable(
    columns: (1fr, auto, 1fr),
    format: (none, none, none),
    [*MuJoCo / VTune Metric*], [*Measured*], [*Interpretation*],
    [Humanoid Control p50], [127.1 ns], [50,000 closed-loop steps],
    [Humanoid Control p99], [181.7 ns], [vs. 486.2 ns industry best],
    [Humanoid Control p99.9], [2,665.5 ns], [Closed-loop OS jitter tail],
    [`>5 us` Misses], [19 (0.04%)], [vs. 0.11% baseline],
    [VTune TMAM L3 Bound], [0.3% vs. 2.1%], [7.0x lower (pinned L1/L2)],
    [Telemetry Drops], [0], [Exact conservation verified],
  ),
  caption: [50,000-step DeepMind MuJoCo 4.1.0 Humanoid and Intel VTune TMAM breakdown.],
)

== HFT Limit Order Book (200,000 Orders) and Tail-Latency Profile
We further evaluated a 200,000-order HFT LOB matching benchmark comparing dense linear scanning (`Linear`) against Octulip's two-level bitmap policy (`Bitmap2L`). As summarized in Table VII, `Bitmap2L` incurs a modest static cost of +73 instructions and +12 branches on dense books while achieving a 4.00x speedup on sparse order books. The full-stack harness (`benchmarks/sector_branch/octulip_hft_lob_bench.cpp`) also records `Baseline_mimalloc_Quill` (`odygrd/quill v14.1.0`, fixed `8 MiB BoundedDropping` queue pinned to Core 12): in the published repository baseline table (`README.md`), `Octulip_LOB_FullStack` (`Linear`) achieves 249.1 ns p50, 421.6 ns p99, 626.2 ns p99.9, and 2,027.3 ns p99.99 (5.44 M_ord/s), whereas `Baseline_mimalloc_Quill` records 99.3 ns p50, 1,687.5 ns p99, 2,358.5 ns p99.9, and 31,287.1 ns p99.99 (2.82 M_ord/s, 4,800 drops). Figure 4 plots the log-scale tail-latency quantiles for 16 KB `PetalSwap` (`22.7, 23.6, 29.1, 182.3` ns) against `mimalloc v3.7.2` cross-core (`92.5, 379.3, 491.1, 5217.6` ns) and the 185.0 ns Theorem 2 analytical WCET ceiling. OS pacing ablations via `tracy-csvexport` (Table VIII) confirm reduced scheduler jitter under isolated P-core pinning; an extended LLC capacity failure-frontier sweep is planned for multi-socket follow-up hardware.

#figure(
  ztable(
    columns: (1fr, auto, 1fr),
    format: (none, none, none),
    [*LOB Policy Gate*], [*Measured Delta*], [*Workload Outcome*],
    [`Bitmap2L` vs. `Linear`], [+73 insns / +12 br], [Compact dense overhead],
    [Sparse LOB (200k orders)], [4.00x speedup], [Zero heap allocations],
  ),
  caption: [200,000-order HFT LOB policy comparison (`Linear` vs. `Bitmap2L`).],
)

#figure(
  ztable(
    columns: (1fr, auto, 1fr),
    format: (none, none, none),
    [*OS Pacing Configuration*], [*Tail Behavior*], [*Primary Bottleneck*],
    [Unpinned / Core 0 Active], [Elevated spikes], [DPC/ISR preemption jitter],
    [Pinned P-Core (No Core 0)], [Tight p99/p99.9], [Isolated L1/L2 residency],
    [P-Core + E-Core DuckDB], [0 hot-path stalls], [Decoupled cold I/O drain],
  ),
  caption: [Qualitative OS pacing ablation summary (`tracy-csvexport` trace observations).],
)

#figure(
  lq.diagram(
    width: 7.4cm,
    height: 4.4cm,
    xlabel: [Latency Quantile (0=p50, 1=p99, 2=p99.9, 3=p99.99)],
    ylabel: [Latency (ns, log scale)],
    yscale: "log",
    ylim: (10, 10000),
    yaxis: (ticks: (10, 100, 1000, 10000)),
    lq.plot((0, 1, 2, 3), (22.7, 23.6, 29.1, 182.3), label: [Octulip 16 KB PetalSwap], mark: "o"),
    lq.plot((0, 1, 2, 3), (92.5, 379.3, 491.1, 5217.6), label: [mimalloc v3.7.2 (Cross-Core)], mark: "s"),
    lq.plot((0, 1, 2, 3), (185.0, 185.0, 185.0, 185.0), label: [Theorem 2 Ceiling (185 ns)], stroke: (paint: red, dash: "dashed")),
  ),
  caption: [Log-scale tail-latency profile (16 KB PetalSwap vs. `mimalloc v3.7.2` cross-core) relative to the 185 ns Theorem 2 WCET ceiling.],
)

= Threats to Validity and Discussion
Several platform and architectural boundaries merit explicit discussion. First, x86-64 Total Store Ordering (TSO) provides stronger hardware ordering guarantees than ARMv8 weak memory models @alglave2014herding @reghenzani2019preempt; although our `aarch64` CI lanes pass ASan/UBSan/TSan and our synchronization primitives use explicit acquire/release semantics (with `verify/genmc_*.cpp` wired to path-filtered `genmc -rc11` CI checks), extended multi-hour bare-metal ARM64 soak tests and Dat3M `aarch64.cat` verification remain important. Second, system management interrupts (SMI) and OS deferred procedure calls (DPC) operate outside userspace visibility on Windows 11, placing a lower bound on single-sample maxima compared to a tuned Linux `PREEMPT_RT` kernel. Third, fixed 16 KB bank granularity does not incur an unmitigated small-payload penalty because `PetalSlabView<T>` already packs 64B--256B objects at 99.61% spatial utilization (Lemma 1); however, payloads exceeding 16 KB require multi-bank chaining or compile-time arena sizing. Fourth, `HardenedCodec` performs lightweight hot-path cell masking and 48-byte tamper detection via a 2-round CTR AES-NI transform with a 128-to-64 XOR fold; deployments requiring full cryptographic authenticated encryption should adopt a standardized AEAD construction such as AEGIS @rfc10032aegis.

= Conclusion
Octulip Core v2.4.1 demonstrates that lock-free octahedral petal pointer-swapping, TLC2 formal verification across seven TLA+ specifications, 38 machine-checked Lean 4 core theorems (`0 sorry`), ARM64 Neoverse-N2 weak-memory soak stability, cross-process SHM IPC, and chunked-v2 zero-stall DuckDB/crash telemetry coexist within a single deterministic userspace runtime. By replacing inter-stage `memcpy` operations with bounded $cal(O)(1)$ pointer-swaps across the dual cubical graph $Q_3$, Octulip achieves 22.7 ns median 16 KB handoffs, 16.9x lower p99.9 latency (29.1 ns vs. 491.1 ns), 10.4--14.0x single-line `Seqlock` reader gains, 7.0x lower L3 Bound stalls (0.3% vs. 2.1%) under Intel VTune TMAM, and 4.00x sparse HFT LOB speedups while maintaining 14/14 green dual-repo CI.
