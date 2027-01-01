# Octulip Flight-Test Console — Mission-Critical Aerospace Design System (`DESIGN.md`)

- **Mode:** Operate (high-density desktop command & telemetry console, zero marketing chrome)
- **Visual Direction:** Calm matte aerospace dark/light instrumentation aligned to approved reference comps (Siemens iX, OpenBridge, Astro UXDS, Palantir Blueprint, Carbon/Cloudscape synthesis)
- **Static Footprint:** Zero Node/npm/Vite dependencies; strictly 5 allowlisted assets (`index.html`, `styles.css`, `app.js`, `oscilloscope.js`, `quadrotor_view.js`).

---

## 1. CSS Design Tokens (`styles.css`)

```css
/* Operational Night (Default — Dark) */
:root, html[data-theme="dark"] {
  color-scheme: dark;
  --bg-canvas:    #0D1014;
  --bg-surface:   #11151A;
  --bg-panel:     #151A20;
  --bg-well:      #12161B;
  --bg-elevated:  #1B2129;
  --bg-hover:     #1E252E;
  --border:       #252C35;
  --border-strong:#343D49;

  --ink:          #E6EBF1;
  --ink-soft:     #A6B0BC;
  --ink-muted:    #788391;

  --status-normal:   #22A06B; --status-normal-soft:   rgba(34, 160, 107, 0.14);
  --status-standby:  #5698C3; --status-standby-soft:  rgba(86, 152, 195, 0.14);
  --status-caution:  #D4A72C; --status-caution-soft:  rgba(212, 167, 44, 0.14);
  --status-serious:  #C68B46; --status-serious-soft:  rgba(198, 139, 70, 0.16);
  --status-critical: #D94848; --status-critical-soft: rgba(217, 72, 72, 0.16);
  --status-off:      #8C95A2; --status-off-soft:      rgba(140, 149, 162, 0.12);

  --trace-oct:   var(--status-normal);
  --trace-ghost: var(--status-serious);
  --grid-line:   rgba(148, 163, 184, 0.09);
  --grid-axis:   rgba(148, 163, 184, 0.28);
}

/* Operational Day (Light — WCAG AA >= 4.5:1) */
html[data-theme="light"] {
  color-scheme: light;
  --bg-canvas:    #F2F4F7;
  --bg-surface:   #FFFFFF;
  --bg-panel:     #FFFFFF;
  --bg-well:      #F7F8FA;
  --bg-elevated:  #ECEFF3;
  --bg-hover:     #E4E8EE;
  --border:       #DCE1E7;
  --border-strong:#BCC5D0;

  --ink:          #111827;
  --ink-soft:     #374151;
  --ink-muted:    #5B6472;

  --status-normal:   #15803D; --status-normal-soft:   rgba(21, 128, 61, 0.11);
  --status-standby:  #0F5C8E; --status-standby-soft:  rgba(15, 92, 142, 0.11);
  --status-caution:  #8A5A00; --status-caution-soft:  rgba(138, 90, 0, 0.11);
  --status-serious:  #B45309; --status-serious-soft:  rgba(180, 83, 9, 0.12);
  --status-critical: #B91C1C; --status-critical-soft: rgba(185, 28, 28, 0.11);
  --status-off:      #4B5563; --status-off-soft:      rgba(75, 85, 99, 0.10);

  --trace-oct:   var(--status-normal);
  --trace-ghost: var(--status-serious);
  --grid-line:   rgba(17, 24, 39, 0.08);
  --grid-axis:   rgba(17, 24, 39, 0.24);
}
```

---

## 2. Layout & Component Architecture

- **Top bar (`44px`):** `OCTULIP FLIGHT-TEST CONSOLE` + Astro status pill + `v2.6` tag + `1.0 ms DEADLINE`; right: `T+HH:MM:SS.mmm · TICK —`, `[Space] PAUSE`, `[☼ | ☾]` segmented theme toggle, `POST-MORTEM` button.
- **Left Sidebar (`200px`, collapsible):** `▾ SUBSYSTEMS` tree (`Hot Plane (Core)`: `SpscTulip P0`/`P1`/`P2–P7`/`Recorder 64B`; `Cold Plane (IPC)`: `Shield`/`Dump Reader`; `Baseline (Octahedral)`: `Ghost Mutex`; `Fault Injection`: 3 sliding switches + `SIGSEGV` `ARM`/`ARMED` button) + bottom-pinned live `ws://<host>/ws` status (`CONNECTED` / `OFF · NO LINK`).
- **Unified 5-Cell KPI Strip (single rounded-`6px` bordered card with 4 internal `1px` dividers):** `p50 LATENCY`, `DEADLINE BUDGET` (`% FREE` + `3px` horizontal progress bar + `% used`, `OVER` when exceeded, `—` / `NO LINK` offline), `XYZ DEVIATION`, `TICK COUNT`, `SHIELD STATUS`.
- **Center Split (2 rounded-`6px` bordered cards):**
  - Left: `Flight Dynamics & HIL Trajectory` — unified canvas drawing **OpenBridge Pitch Ladder & Roll Compass Dial** (~44% left) + **Isometric 3D CAD Quadrotor with smooth curved emerald Octulip & dashed bronze Ghost trajectories** (~56% right); footer `P: — R: — Y: — ALT: —`.
  - Right: `Streaming Latency Oscilloscope` — `[ LOG10 | LINEAR ]` + `[ 60 | 120 | 240 ]` window buttons + `CHANNELS: OCTULIP · GHOST` legend + emerald solid area trace + dashed bronze ghost trace + `1.0 ms CRITICAL DEADLINE (1000 µs)` line + `p50 · p99 · p99.9 · max` footer.
- **Bottom Card — `EVENT & TELEMETRY LOG`:** `[auto-scroll]`, `Search…` with `<label>`, all 7 filter pills (`ALL | ● NORM | ○ STBY | ◆ CAUT | ▲ SER | ⬣ CRIT | — OFF`), exact column order `TICK | LEVEL | SUBSYSTEM | OCTULIP | GHOST | EVENT / TELEMETRY MESSAGE | TIMESTAMP` (right-aligned `TIMESTAMP`).
- **Slide-Over Post-Mortem Drawer (`430px`):** `OK` status badge, FNV-1a64 copy box, 4 forensic tiles, Pre-Crash Timeline Scrubber (`seq`, `t_ns` offset in `µs`, `SampleFlags`), 4 artifact downloads (`trace.mcap`, `trace.pftrace`, `foxglove-layout.json`, `flight_dump.bin`).

---

## 3. Mandatory Engineering Rules

1. **Strict Token Binding:** Zero hardcoded status hex codes outside `:root` / `html[data-theme=...]` blocks; every state uses `var(--status-*)`.
2. **Astro UXDS Inline SVG Shapes:** Every status badge (topbar, tree, filter chips, table rows) pairs color + label with inline SVG shape (`NORMAL` circle, `STANDBY` hollow circle, `CAUTION` diamond, `SERIOUS` triangle, `CRITICAL` octagon, `OFF` line).
3. **Unambiguous Deadline Budget:** Dynamic `% FREE` + `% used` horizontal bar (`OVER` when >100% used, `—` / `NO LINK` offline).
4. **Zero Dummy / Zombie Data:** Initial state and WS close state strictly render `OFF · NO LINK` (`—`). All numbers come directly from `ws://<host>/ws`, `POST /api/chaos`, `GET /api/postmortem`, and `GET /api/artifact/*`.
5. **Typography & Numeric Stability:** `IBM Plex Sans` + `IBM Plex Mono` with `font-variant-numeric: tabular-nums` and `'en-US'` formatting.
