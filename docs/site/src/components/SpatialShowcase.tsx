import React, { Suspense, useEffect, useRef, useState } from 'react';
import { Eye, EyeOff, Layers, Pause, Play, RotateCcw } from 'lucide-react';
import type {
  CryoInstrumentHandle,
  CryoTelemetryReadout,
  HoveredPetalInfo,
  InstrumentMode,
  StationId,
} from '../lib/cryoInstrument';

const BenchmarkLab = React.lazy(() => import('./BenchmarkLab'));
const GenmcTimeline = React.lazy(() => import('./GenmcTimeline'));
const WasmKernelLab = React.lazy(() => import('./WasmKernelLab'));
const ProofExplorer = React.lazy(() => import('./ProofExplorer'));
const QuickstartTerminal = React.lazy(() => import('./QuickstartTerminal'));

interface Props {
  leanOpen: number;
  leanModules: number;
  tlaCount: number;
  genmcCount: number;
  rtsanCount: number;
}

const STATIONS: Array<{ id: StationId; label: string; key: string }> = [
  { id: 'overview', label: 'Overview', key: '1' },
  { id: 'benchmarks', label: 'Benchmarks', key: '2' },
  { id: 'rc11', label: 'RC11 Bug', key: '3' },
  { id: 'kernel', label: 'Live Kernel', key: '4' },
  { id: 'proofs', label: 'Proofs & Embed', key: '5' },
];

function LabFallback({ label }: { label: string }) {
  return (
    <div className="specimen-panel p-8 font-mono-tech text-xs text-[var(--ink-muted)]" data-surface="paper">
      Loading {label}…
    </div>
  );
}

export default function SpatialShowcase({ leanOpen, leanModules, tlaCount, genmcCount, rtsanCount }: Props) {
  const mountRef = useRef<HTMLDivElement | null>(null);
  const handleRef = useRef<CryoInstrumentHandle | null>(null);

  const [station, setStation] = useState<StationId>('overview');
  const [panelOpen, setPanelOpen] = useState(true);
  const [exploded, setExploded] = useState(false);
  const [mode, setMode] = useState<InstrumentMode>('single');
  const [paused, setPaused] = useState(false);
  const [fallback, setFallback] = useState(false);
  const [hovered, setHovered] = useState<HoveredPetalInfo | null>(null);
  const [lastClickMsg, setLastClickMsg] = useState<string>('');
  const [readout, setReadout] = useState<CryoTelemetryReadout>({
    tier: 'HIGH',
    modelLoaded: false,
    envSource: 'procedural',
    wasmReady: false,
    binaryBytes: 3550,
    totalSwaps: 0,
    totalQ3Hops: 0,
    nsPerSwap: 22.7,
    rmwInstructions: 0,
    activePetals: 24,
  });

  useEffect(() => {
    const el = mountRef.current;
    if (!el) return;
    const prefersReduced = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    setPaused(prefersReduced);

    let cancelled = false;
    (async () => {
      try {
        const { mountCryoInstrument } = await import('../lib/cryoInstrument');
        if (cancelled || !mountRef.current) return;
        const handle = await mountCryoInstrument({
          container: mountRef.current,
          onReadout: (d) => {
            if (!cancelled) {
              setReadout(d);
              if (d.tier === 'NO_WEBGL') setFallback(true);
            }
          },
          onHoverPetal: (info) => {
            if (!cancelled) setHovered(info);
          },
          onClickPetal: (poolId, petalIdx) => {
            if (!cancelled) {
              setLastClickMsg(`Pool ${poolId} · Petal ${petalIdx} → fired 25,000 swaps & Q3 XOR ripple`);
              window.setTimeout(() => setLastClickMsg(''), 2800);
            }
          },
          onContextLost: () => {
            if (!cancelled) setFallback(true);
          },
        });
        if (cancelled) {
          handle.dispose();
          return;
        }
        handleRef.current = handle;
      } catch {
        if (!cancelled) setFallback(true);
      }
    })();

    return () => {
      cancelled = true;
      handleRef.current?.dispose();
      handleRef.current = null;
    };
  }, []);

  // Keyboard station shortcuts (1–5) & E for explode CAD
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.target instanceof HTMLInputElement || e.target instanceof HTMLTextAreaElement) return;
      if (e.key >= '1' && e.key <= '5') {
        const target = STATIONS[Number(e.key) - 1];
        if (target) goToStation(target.id);
      } else if (e.key === 'e' || e.key === 'E') {
        setExploded((prev) => {
          const next = !prev;
          handleRef.current?.setExploded(next);
          return next;
        });
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  });

  const goToStation = (next: StationId) => {
    setStation(next);
    setPanelOpen(true);
    handleRef.current?.setStation(next, true);
  };

  const togglePanel = () => {
    setPanelOpen((prev) => {
      const next = !prev;
      handleRef.current?.setStation(station, next);
      return next;
    });
  };

  const toggleExplode = () => {
    setExploded((prev) => {
      const next = !prev;
      handleRef.current?.setExploded(next);
      return next;
    });
  };

  const toggleMode = () => {
    setMode((prev) => {
      const next: InstrumentMode = prev === 'single' ? 'multi' : 'single';
      handleRef.current?.setMode(next);
      return next;
    });
  };

  const togglePause = () => {
    setPaused((prev) => {
      const next = !prev;
      handleRef.current?.setPaused(next);
      return next;
    });
  };

  const handleReset = () => {
    handleRef.current?.resetView();
  };

  const isDrawerStation = station !== 'overview';
  const base = (import.meta.env.BASE_URL || '/').replace(/\/$/, '');

  return (
    <div className="spatial-root" data-surface="cryo">
      {/* LAYER 0: Persistent Full-Viewport Interactive 3D CAD World */}
      <div className="spatial-canvas-wrap">
        {!fallback ? (
          <div
            ref={mountRef}
            className="w-full h-full cursor-grab active:cursor-grabbing outline-none"
            tabIndex={0}
            role="application"
            aria-label="Full-viewport interactive 3D Octulip Q3 CAD instrument. Drag or use arrow keys to orbit, Ctrl+scroll or plus/minus to zoom, E to explode CAD, R to reset, 1 to 5 to switch stations."
          />
        ) : (
          <div className="w-full h-full flex items-center justify-center p-6 bg-[var(--bg)]">
            <img
              src={`${base}/og-octulip.svg`}
              alt="Octulip Core Q3 hypercube and 24 cache-line-isolated petals schematic"
              className="max-w-full max-h-full object-contain"
            />
          </div>
        )}
      </div>

      {/* Direct Raycast Hover Readout Chip (Layer 40, pointer-events-none) */}
      {hovered && (
        <div
          className="pointer-events-none fixed z-[var(--z-drawer)] px-2.5 py-1.5 rounded-[2px] border border-[var(--accent)] bg-[rgba(11,13,18,0.92)] font-mono-tech text-xs text-[var(--ink)] tabular-nums"
          style={{
            left: Math.min(hovered.screenX + 14, typeof window !== 'undefined' ? window.innerWidth - 220 : 1000),
            top: Math.max(hovered.screenY - 38, 72),
          }}
        >
          Pool {hovered.poolId} · Petal {hovered.petalIndex} ·{' '}
          <span style={{ color: 'var(--accent)' }}>{hovered.stateLabel}</span> · 64B
        </div>
      )}

      {/* Click Ripple Feedback Toast (Layer 80) */}
      {lastClickMsg && (
        <div
          role="status"
          aria-live="polite"
          className="fixed top-20 left-1/2 -translate-x-1/2 z-[var(--z-modal)] px-4 py-2 rounded-[2px] border border-[var(--signal-ok)] bg-[rgba(11,13,18,0.94)] font-mono-tech text-xs text-[var(--signal-ok)]"
        >
          {lastClickMsg}
        </div>
      )}

      {/* LAYER 20: Minimal Top Spatial Bar */}
      <header className="spatial-topbar" data-surface="cryo">
        <div className="flex items-center gap-3 min-w-0">
          <button
            type="button"
            onClick={() => goToStation('overview')}
            className="inline-flex items-center gap-2 text-[var(--ink)] bg-transparent border-0 p-0 cursor-pointer font-semibold text-sm tracking-tight"
          >
            <svg width="18" height="18" viewBox="0 0 24 24" aria-hidden="true">
              <rect x="2" y="2" width="20" height="20" fill="none" stroke="var(--accent)" strokeWidth="2" />
              <rect x="7" y="7" width="10" height="10" fill="var(--accent-solid)" />
            </svg>
            <span>Octulip Core</span>
          </button>
          <span className="hidden sm:inline-block font-mono-tech text-xs px-1.5 py-0.5 border border-[var(--border-ui)] text-[var(--ink-secondary)] rounded-[2px]">
            v2.6.0
          </span>
          <span className="hidden xl:inline-flex items-center gap-1.5 font-mono-tech text-xs text-[var(--ink-secondary)] tabular-nums">
            <span
              className="w-2 h-2 rounded-full inline-block"
              style={{ backgroundColor: readout.wasmReady ? 'var(--signal-ok)' : 'var(--accent)' }}
              aria-hidden="true"
            />
            WASM {readout.totalSwaps.toLocaleString('en-US')} swaps · {mode === 'single' ? '0 RMW' : 'Q3 CAS'}
          </span>
        </div>

        <div className="flex items-center gap-2">
          <button
            type="button"
            className="btn-chip hidden sm:inline-flex"
            aria-pressed={exploded}
            onClick={toggleExplode}
            title="Explode or assemble CAD model (E)"
          >
            <Layers size={14} aria-hidden="true" />
            <span>{exploded ? 'Assemble' : 'Explode CAD'}</span>
          </button>
          <button
            type="button"
            className="btn-chip hidden md:inline-flex"
            aria-pressed={mode === 'multi'}
            onClick={toggleMode}
          >
            {mode === 'single' ? '0 RMW' : 'Q3 CAS'}
          </button>
          <button
            type="button"
            className="btn-chip"
            aria-pressed={!panelOpen}
            onClick={togglePanel}
            title="Toggle pure 3D free-roam inspection"
          >
            {panelOpen ? <Eye size={14} aria-hidden="true" /> : <EyeOff size={14} aria-hidden="true" />}
            <span className="hidden sm:inline">{panelOpen ? 'Inspect 3D' : 'Show Lab'}</span>
          </button>
          <button
            type="button"
            className="btn-ghost !px-2.5 hidden sm:inline-flex"
            onClick={togglePause}
            aria-label={paused ? 'Resume 3D animation' : 'Pause 3D animation'}
          >
            {paused ? <Play size={14} aria-hidden="true" /> : <Pause size={14} aria-hidden="true" />}
          </button>
          <button
            type="button"
            className="btn-ghost !px-2.5 hidden sm:inline-flex"
            onClick={handleReset}
            aria-label="Reset camera view"
          >
            <RotateCcw size={14} aria-hidden="true" />
          </button>
          <a
            href="https://github.com/Fabulous-Samurai/octulip-core"
            className="btn-secondary !px-3"
            target="_blank"
            rel="noopener noreferrer"
          >
            GitHub
          </a>
        </div>
      </header>

      {/* LAYER 10: Station 1 Overview — Left Editorial Glass Monolith (60% Right Open 3D!) */}
      {panelOpen && station === 'overview' && (
        <section id="spatial-panel" className="spatial-hero-monolith" data-surface="cryo" aria-label="Overview">
          <div className="section-eyebrow">
            GNU AGPL-3.0 Open-Core · C++26 Real-Time Kernel
          </div>

          <h1 className="mt-3 text-3xl sm:text-4xl font-bold tracking-tight text-[var(--ink)] leading-[1.1]">
            Deterministic C++26 memory supervision, verified down to RC11.
          </h1>

          <p className="mt-4 text-sm sm:text-base text-[var(--ink-secondary)] leading-relaxed m-0">
            Triple-buffered Tulip Memory Architecture over a Q3 hypercube graph with zero-copy SHM IPC and non-blocking flight observability. Now running as an interactive CAD assembly in WebGL2.
          </p>

          <div className="mt-5 flex flex-wrap gap-3">
            <a
              href="https://github.com/Fabulous-Samurai/octulip-core/releases/tag/v2.6.0"
              className="btn-primary"
            >
              Download Release v2.6.0
            </a>
            <button type="button" className="btn-secondary" onClick={() => goToStation('benchmarks')}>
              Explore Benchmarks
            </button>
          </div>

          <dl className="mt-6 pt-5 border-t border-[var(--border)] grid grid-cols-2 gap-x-6 gap-y-4 m-0">
            <div>
              <dt className="font-mono-tech text-xs text-[var(--ink-muted)]">16 KiB PetalSwap p50</dt>
              <dd className="mt-1 m-0 font-mono-tech text-xl sm:text-2xl font-semibold text-[var(--ink)] tabular-nums">
                22.7 ns
              </dd>
            </div>
            <div>
              <dt className="font-mono-tech text-xs text-[var(--ink-muted)]">SHM Zero-Copy p50</dt>
              <dd className="mt-1 m-0 font-mono-tech text-xl sm:text-2xl font-semibold text-[var(--accent)] tabular-nums">
                321 ns
              </dd>
            </div>
            <div>
              <dt className="font-mono-tech text-xs text-[var(--ink-muted)]">Lean 4 Open-Core</dt>
              <dd className="mt-1 m-0 font-mono-tech text-xl sm:text-2xl font-semibold text-[var(--ink)] tabular-nums">
                {leanOpen} thms
              </dd>
            </div>
            <div>
              <dt className="font-mono-tech text-xs text-[var(--ink-muted)]">SonarCloud Gate</dt>
              <dd className="mt-1 m-0 font-mono-tech text-xl sm:text-2xl font-semibold tabular-nums" style={{ color: 'var(--signal-ok)' }}>
                OK · 95.5%
              </dd>
            </div>
          </dl>

          <p className="mt-5 font-mono-tech text-xs text-[var(--ink-muted)] m-0">
            Drag to orbit · Click any 3D petal to fire a Q3 XOR hop · Press <strong className="text-[var(--ink-secondary)]">E</strong> to explode CAD
          </p>
          <p className="mt-1 font-mono-tech text-xs text-[var(--ink-muted)] m-0">
            Asset: {readout.modelLoaded ? 'octulip_core.glb (CAD)' : 'Loading CAD…'} · Env: {readout.envSource === 'hdr-webp' ? 'Studio HDR' : 'PMREM'} · {readout.tier} · AgX
          </p>
        </section>
      )}

      {/* LAYER 10: Stations 2–5 — Right-Docked Swiss Technical Monograph Drawer */}
      {panelOpen && isDrawerStation && (
        <aside id="spatial-panel" className="spatial-drawer" data-surface="paper" aria-label="Technical specimen drawer">
          <div className="p-5 sm:p-8 space-y-8 pb-24">
            {station === 'benchmarks' && (
              <>
                <div className="space-y-2">
                  <span className="section-eyebrow">Empirical Measurements · Zero Synthetic Delays</span>
                  <h2 className="text-2xl font-bold text-[var(--ink)]">
                    Why flat memory breaks under contention
                  </h2>
                  <p className="text-sm sm:text-base text-[var(--ink-secondary)] leading-relaxed m-0">
                    Global allocators hide latency variance inside locks until tail spikes breach control deadlines. Every mark plots a discrete measured quantile directly from CI and pinned-core runs.
                  </p>
                </div>
                <Suspense fallback={<LabFallback label="Benchmark Caliper Ruler" />}>
                  <BenchmarkLab />
                </Suspense>
                <div className="grid grid-cols-1 sm:grid-cols-3 border-t border-b border-[var(--border)] divide-y sm:divide-y-0 sm:divide-x divide-[var(--border)]">
                  <div className="py-4 sm:pr-4">
                    <div className="font-mono-tech text-xs font-semibold text-[var(--accent)]">FEED STAGE</div>
                    <p className="mt-1 text-xs text-[var(--ink-secondary)] m-0">
                      Claim idle 16&nbsp;KiB petal, write payload in place, publish via <code>memory_order_release</code>.
                    </p>
                  </div>
                  <div className="py-4 sm:px-4">
                    <div className="font-mono-tech text-xs font-semibold text-[var(--signal-ok)]">GRAIN STAGE</div>
                    <p className="mt-1 text-xs text-[var(--ink-secondary)] m-0">
                      Process on <code>alignas(64)</code> isolated slots — 0 RMW instructions in single-owner mode.
                    </p>
                  </div>
                  <div className="py-4 sm:pl-4">
                    <div className="font-mono-tech text-xs font-semibold text-[var(--signal-warn)]">HARVEST STAGE</div>
                    <p className="mt-1 text-xs text-[var(--ink-secondary)] m-0">
                      Drain under pointer ownership checks and recycle back onto Q3, keeping p99.9 at 29.1&nbsp;ns.
                    </p>
                  </div>
                </div>
              </>
            )}

            {station === 'rc11' && (
              <>
                <div className="space-y-2">
                  <span className="section-eyebrow">Signature Proof Incident · Real Production Fix</span>
                  <h2 className="text-2xl font-bold text-[var(--ink)]">
                    One relaxed store broke C++20/RC11. GenMC caught it in 0.15&nbsp;s.
                  </h2>
                  <p className="text-sm sm:text-base text-[var(--ink-secondary)] leading-relaxed m-0">
                    Toggle between buggy <code>relaxed</code> and fixed <code>release</code> — the live 3D Q3 bridge on the left reacts in real time.
                  </p>
                </div>
                <Suspense fallback={<LabFallback label="RC11 Causality Board" />}>
                  <GenmcTimeline />
                </Suspense>
              </>
            )}

            {station === 'kernel' && (
              <>
                <div className="space-y-2">
                  <span className="section-eyebrow">Interactive Specimen · Zero Mock Data</span>
                  <h2 className="text-2xl font-bold text-[var(--ink)]">
                    Run the real C++26 kernel in your browser
                  </h2>
                  <p className="text-sm sm:text-base text-[var(--ink-secondary)] leading-relaxed m-0">
                    A 3,550-byte freestanding WebAssembly SIMD128 build drives both the oscilloscope below and the exploded 24-petal CAD assembly on the left.
                  </p>
                </div>
                <Suspense fallback={<LabFallback label="WASM Kernel Lab" />}>
                  <WasmKernelLab />
                </Suspense>
              </>
            )}

            {station === 'proofs' && (
              <>
                <div className="space-y-2">
                  <span className="section-eyebrow">Machine-Checked Evidence</span>
                  <h2 className="text-2xl font-bold text-[var(--ink)]">
                    Verification constellation &amp; quickstart
                  </h2>
                  <p className="text-sm sm:text-base text-[var(--ink-secondary)] leading-relaxed m-0">
                    {leanOpen} open-core Lean 4 theorems ({leanModules} modules, 0 <code>sorry</code>), {tlaCount} TLA+/TLC2 specs, {genmcCount} GenMC RC11 drivers, and {rtsanCount} Clang 20 RTSan paths.
                  </p>
                </div>
                <Suspense fallback={<LabFallback label="Proof Constellation" />}>
                  <ProofExplorer />
                </Suspense>
                <Suspense fallback={<LabFallback label="Quickstart Terminal" />}>
                  <QuickstartTerminal />
                </Suspense>

                <div className="grid grid-cols-1 sm:grid-cols-2 border border-[var(--border)] bg-[var(--surface)] rounded-[2px] divide-y sm:divide-y-0 sm:divide-x divide-[var(--border)]">
                  <div className="p-5 space-y-2">
                    <div className="font-mono-tech text-xs font-semibold text-[var(--signal-ok)] uppercase">
                      Open-Core · GNU AGPL-3.0
                    </div>
                    <p className="text-xs text-[var(--ink-secondary)] leading-relaxed m-0">
                      C++26 TMA supervisor, SPSC/Q3, SHM IPC, MCAP/Perfetto/Arrow C exporters, {leanOpen} Lean 4 theorems, TLA+ &amp; GenMC models.
                    </p>
                    <a
                      href="https://github.com/Fabulous-Samurai/octulip-core"
                      className="btn-secondary mt-2"
                      target="_blank"
                      rel="noopener noreferrer"
                    >
                      Browse Open-Core
                    </a>
                  </div>
                  <div className="p-5 space-y-2">
                    <div className="font-mono-tech text-xs font-semibold text-[var(--accent)] uppercase">
                      Commercial · Air-Gapped LTS
                    </div>
                    <p className="text-xs text-[var(--ink-secondary)] leading-relaxed m-0">
                      Closed-source OEM linkage, signed Ed25519 LicenseV2 compliance, LTS backports, and formal verification dossiers.
                    </p>
                    <a
                      href="mailto:152120231067@ogrenci.ogu.edu.tr?subject=Octulip%20Core%20Commercial%20License"
                      className="btn-secondary mt-2"
                    >
                      Commercial Terms
                    </a>
                  </div>
                </div>

                <footer className="pt-4 border-t border-[var(--border)] font-mono-tech text-xs text-[var(--ink-muted)]">
                  © 2026–2027 Efe Sevil · Eskişehir Osmangazi University ·{' '}
                  <a href="https://github.com/Fabulous-Samurai" className="text-[var(--ink)] underline">
                    @Fabulous-Samurai
                  </a>
                </footer>
              </>
            )}
          </div>
        </aside>
      )}

      {/* LAYER 20: Bottom Floating Frosted Spatial Station Dock */}
      <nav className="spatial-dock" data-surface="cryo" aria-label="3D experience stations">
        {STATIONS.map((st) => {
          const active = station === st.id;
          return (
            <button
              key={st.id}
              type="button"
              className="spatial-dock-btn"
              aria-current={active ? 'step' : undefined}
              onClick={() => goToStation(st.id)}
            >
              <span className="hidden sm:inline opacity-70">{st.key}</span>
              <span>{st.label}</span>
            </button>
          );
        })}
      </nav>
    </div>
  );
}
