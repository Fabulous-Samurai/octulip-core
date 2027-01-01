# Promote `flight_telemetry` and Standard Observability Exporters to Public `octulip-core`

`octulip-core` (`AGPL-3.0`) previously kept all `extensions/` modules—including `flight_telemetry`—and the legacy `tools/visualizer-pro/` demo outside the public export allowlist (`ADR-0001`). We decided to refine that **Open-Core Boundary** by promoting the deterministic flight-telemetry subsystem (`FlightRecorder`, `CrashDumper`, `TelemetrySample`, and `flight_dump_reader`), native zero-dependency **`MCAP` / `Perfetto` (`.pftrace`)** exporters, a pre-built Foxglove/Lichtblick layout, and a serious, zero-dependency **Flight-Test Console** (`examples/flight_console/`) into public `octulip-core`. This lets external robotics engineers, open-source reviewers, and academic evaluators reproduce crash-safe black-box recovery and inspect nanosecond jitter in industry-standard tools with a single command, while keeping `extensions/` (e.g., `ros2_ipc` and commercial vertical extensions), `ai/`, `paper/`, `security/license_manager.hpp`, and internal `tools/` strictly private.

## Considered Options

- **Keep `extensions/flight_telemetry` private and build separate public exporters on `OctulipTelemetrySnapshot` only:** Rejected because it duplicates the 64-byte **Telemetry Sample** schema, chunked FNV-1a64 **Flight Dump** format, and signal-safe crash recovery logic across two incompatible formats.
- **Move all `extensions/` into `octulip-core`:** Rejected to preserve the **Open-Core Boundary**; ROS 2 middleware integrations and commercial vertical extensions remain outside the lean public kernel.
- **Adopt a React/Vite/Node frontend stack for the Flight-Test Console:** Rejected because introducing `node_modules` and a second build toolchain degrades single-command reproducibility for a zero-dependency C++26 runtime.

## Consequences

- `tools/export_public_core.ps1` and `CMakeLists.txt` will be updated (in the implementation phase) with explicit allowlist entries for the promoted `flight_telemetry` sources, tests, reader, and `examples/flight_console/`, while keeping `extensions/` and all other private paths excluded.
- `flight_dump_reader` gains zero-dependency `--out-mcap` and `--out-pftrace` exporters so existing `flight_dump.bin` captures open directly in Foxglove/Lichtblick/PlotJuggler and `ui.perfetto.dev`.
- The public repository's user-facing showcase replaces the gamified three-drone race aesthetic with a reproducible hardware-in-the-loop **Flight-Test Console** featuring a **Chaos Switchboard** and **Ghost Baseline**.
