# Security Policy

## Supported Versions

Security fixes and sanitizer/hardening updates are maintained on the current release line:

| Version | Supported |
| :--- | :---: |
| `v2.4.x` | Yes |
| `< v2.4.0` | No |

## Reporting a Vulnerability

Please **do not** report security vulnerabilities through public GitHub issues.

Use **GitHub Private Vulnerability Reporting** on the repository:

1. Open the **Security** tab of `Fabulous-Samurai/octulip-core` (or `Fabulous-Samurai/octulip`).
2. Select **Report a vulnerability** and submit a private advisory.

When submitting a report, please include (if available):

* Affected version / commit SHA
* Operating system, CPU architecture (`x86-64` or `ARM64`), and compiler version
* Minimal reproduction steps or sanitizer output (`ASan`, `UBSan`, `TSan`, or `CodeQL` finding)
* Output of `octulip_rt_fingerprint_json` if timing/topology is relevant

## Response SLA

* **Initial acknowledgment:** Within **48 hours**
* **Triage and severity assessment:** Within **5 business days**
* **Fix / advisory target:** Critical issues prioritized for the next patch release; non-critical issues scheduled with coordinated disclosure after a fix is verified under `ASan+UBSan`, `TSan`, and CI.

## Scope Notes

* `octulip-ext-flight-telemetry` is **OFF by default** (`OCTULIP_EXT_FLIGHT_TELEMETRY=OFF`).
* Hardened codec / masking layers (`HardenedCodec`) and licensing checks (`security/license_manager.hpp`) are within scope.
* Benchmark harnesses under `benchmarks/` and synthetic stress tests under `tests/` are generally out of scope unless they demonstrate a vulnerability in core library code.
