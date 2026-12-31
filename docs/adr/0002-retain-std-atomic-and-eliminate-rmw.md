# Retain `std::atomic` and Eliminate RMW Operations via a Single-Owner Supervisor

We retain `std::atomic` across all concurrent boundaries and explicitly reject bypassing it with plain variables, `volatile`, or ad-hoc inline assembly. On x86-64, `std::atomic` loads (`relaxed`/`acquire`) and stores (`relaxed`/`release`) already compile to plain `mov` instructions with zero extra hardware fences; removing `std::atomic` yields zero hardware speedup while introducing C++26 Data Race UB, breaking ARM64 weak-memory ordering, and invalidating TSan and GenMC proofs. The actual hot-path cost in `OctahedralMemorySupervisor` is its seven `LOCK CMPXCHG` (RMW) instructions per `Feed -> Grain -> Harvest` cycle, not `std::atomic` itself. To eliminate that cost safely, we keep `OctahedralMemorySupervisor` for MPMC pools and cross-pool Q3 neighbor swaps, and add a separate type-safe `SpscTulipSupervisor` (`supervisor/spsc_tulip_supervisor.hpp`) for single-owner-per-stage pipelines that executes zero RMW instructions (only `load(acquire/relaxed)` and `store(release/relaxed)` over dedicated 64-byte `PetalSlot` cache lines).

## Considered Options

- **Remove `std::atomic` and rely on x86-64 TSO / `volatile`:** Rejected because compilers assume single-threaded semantics on non-atomic accesses (hoisting loads or eliding loops), ARM64 allows hardware reordering, and formal/sanitizer verification (`TSan`, `GenMC`) breaks.
- **Add unchecked SPSC methods directly onto `OctahedralMemorySupervisor`:** Rejected because an accidental concurrent MPMC caller or cross-pool Q3 neighbor swap on the same `Tulip` would silently race against RMW-free state transitions.
- **Asymmetric barriers (`sys_membarrier` / URCU):** Rejected for the hot `Feed -> Grain -> Harvest` path because kernel-expedited IPIs introduce multi-microsecond tail spikes on updaters and are only suitable for rare reclamation events.

## Consequences

- Pipelines with strictly one Feed, one Grain, and one Harvest owner per pool can opt into `SpscTulipSupervisor` (exposed as the default `OctahedralSupervisor<>` / `OctahedralSupervisor<SupervisorMode::SingleOwner>` policy and `octulip::FastEngine`) to cut RMW count from 7 `LOCK CMPXCHG` instructions to 0 while keeping full C++26, ARM64, TSan, and GenMC RC11 safety.
- Multi-producer, multi-consumer, and cross-pool Q3 swap callers continue using `OctahedralMemorySupervisor` (`OctahedralSupervisor<SupervisorMode::MultiOwner>` and backwards-compatible `octulip::Engine`) unchanged.
- Each `SpscTulipSupervisor` stage cursor and `PetalSlot` resides on its own 64-byte cache line, verified with `static_assert` and standalone `verify/genmc_spsc_tulip.cpp`.
