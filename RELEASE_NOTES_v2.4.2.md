# Octulip Core v2.4.2

Open-core kernel separation, zero-dependency `FetchContent` / `vcpkg` consumer packaging, reproducible artifact evaluation, robotics SHM IPC pipeline, and Ed25519 v2 signed licensing (private commercial build).

## Highlights

- **Open-Core Seam & Zero-Dependency Consumer Experience (`Octulip::octulip_core`):**
  - Separated experimental `ai/`, `colony/`, and `gpu/` modules behind `OCTULIP_ENABLE_EXPERIMENTAL` (`OFF` in `octulip-core`) while keeping all core headers (`include/`, `core/`, `protocol/`, `supervisor/`, `runtime/`, `storage/`, `backend/`, `ecs/`, `simd/`, `security/`) self-contained.
  - Added `OCTULIP_HEADER_ONLY` mode (`Octulip::octulip_core`) requiring zero external dependencies (`DuckDB`, `SQLite3`, `Highway`, `GTest` not required) for 2-minute `FetchContent` integration, `find_package(Octulip)` installs, and local `vcpkg` port (`packaging/vcpkg/ports/octulip-core/`).
- **Formal Verification & Reproducible Artifact Package:**
  - Added single-command `verify/artifact_eval.sh` / `verify/artifact_eval.ps1` orchestrating Lean 4 (`38` theorems, `0 sorry`), TLC2 (`6` positive specs + `ChaseLevBuggy` negative control), GenMC `v0.20.0` RC11 (`genmc_seqlock`, `genmc_spsc`, `genmc_chase_lev`), and MuJoCo 4.1.0 headless benchmarks.
  - Aligned documentation with the GenMC RC11 `ChaseLevDeque::pop()` (`P0982R1`) catch and SonarCloud `95.5%` line coverage (`Quality Gate: OK`).
- **Private Commercial & Extension Hardening (Private Monorepo Only):**
  - Upgraded `LicenseManager` from legacy 20-bit checksums to self-contained RFC 8032 Ed25519 (`OCTU2.<payload>.<sig>`) verification (`security/ed25519_v2.hpp` + `security/license_manager.hpp`) with zero external crypto runtime dependencies, strict `OCTULIP_ENABLE_TEST_LICENSE` test-key gating, and zero private signing seeds in the repository.
  - Added `.github/workflows/private-extensions.yml` (`extensions/flight_telemetry`, `extensions/ros2_ipc`, Ed25519 v2 test/release contracts) and `tools/sonar-private.properties` for offline `sonar-scanner.bat` simulation dumps.
  - Upgraded `extensions/ros2_ipc/` with `MuJoCo -> ShmSeqlockChannel -> LoanedPublisherSink -> PriorityCallbackQueue` end-to-end pipeline and comparative IPC benchmarks.
