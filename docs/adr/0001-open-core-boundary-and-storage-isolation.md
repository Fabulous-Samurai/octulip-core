# Keep Open-Core Lean and Isolate the Legacy Storage Routing Stub

`octulip-core` (`AGPL-3.0`) targets deterministic sub-microsecond memory supervision, lock-free concurrency, shared-memory IPC, and zero-stall telemetry. We decided to keep the public core focused strictly on these foundational primitives—**Tulip**/**Petal**/**Bank**/**Slab** management, lock-free queues, C-ABI telemetry, and formal verification (Lean 4, TLA+ with trace validation, and GenMC)—while keeping vertical domain adapters (e.g., robotics/ROS 2 bridges, flight telemetry readers, HFT integrations, and licensing modules) as external or commercial extensions. In addition, we decided to decouple `storage/async_db_pump.hpp` and `c_api/octulip_c_api.cpp` from `storage/hybrid_engine.hpp` (an intentional routing simulation stub whose SQLite/DuckDB branches are no-ops) and isolate or exclude that stub from `octulip-core` before `v2.5.0`, routing production cold-plane persistence strictly through `storage/duckdb_telemetry_bridge.hpp`.

## Considered Options

- **Keep `storage/hybrid_engine.hpp` in `octulip-core` as a mock router:** Rejected because shipping a stubbed database engine inside the public core undermines auditability and confuses external reviewers evaluating persistence guarantees.
- **Re-implement a full dual SQLite + DuckDB query engine inside `octulip-core`:** Rejected because `storage/duckdb_telemetry_bridge.hpp` already handles production cold-plane persistence and SQL analytics without expanding the dependency footprint of the kernel.
- **Open-source all vertical adapters under `AGPL-3.0`:** Rejected to preserve a clean **Open-Core Boundary** and keep the core surface small enough for exhaustive formal verification and reproducible benchmarking.

## Consequences

- `storage/async_db_pump.hpp` and `c_api/octulip_c_api.cpp` must be refactored to depend on a minimal concrete or sink interface rather than `HybridDatabaseEngine` before `hybrid_engine.hpp` is excluded from the public export allowlist.
- Tests that currently validate the mock router (`test_hybrid_storage.cpp`, portions of `test_coverage_gaps.cpp` and `test_ipc_storage_hardening.cpp`) will either be scoped to experimental builds or migrated to the decoupled sink interface.
- External consumers and reviewers get a smaller, higher-signal kernel where every public storage path performs real, verified persistence.
