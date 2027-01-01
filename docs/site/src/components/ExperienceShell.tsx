import React, { useEffect, useRef, useState } from 'react';
import { OctulipWorldController, type WorldMode } from '../lib/octulipWorld';
import BenchmarkLab from './BenchmarkLab';
import GenmcTimeline from './GenmcTimeline';
import ProofExplorer from './ProofExplorer';
import QuickstartTerminal from './QuickstartTerminal';
import { Cpu, Network, Radio, ShieldCheck, X, Zap } from 'lucide-react';

export type DrawerTab = 'benchmarks' | 'genmc' | 'proofs' | 'quickstart' | 'licensing';

const MODES: Array<{ id: WorldMode; label: string; icon: React.ReactNode }> = [
  { id: 'tulip', label: 'TULIP', icon: <Cpu size={16} aria-hidden="true" /> },
  { id: 'q3', label: 'Q3', icon: <Network size={16} aria-hidden="true" /> },
  { id: 'shm', label: 'SHM', icon: <Radio size={16} aria-hidden="true" /> },
  { id: 'chaos', label: 'CHAOS', icon: <Zap size={16} aria-hidden="true" /> },
  { id: 'proof', label: 'PROOF', icon: <ShieldCheck size={16} aria-hidden="true" /> },
];

const ACT_IDS = ['act-hero', 'act-nadir', 'act-ivory', 'act-chaos', 'act-proof', 'act-launch'];

const DRAWER_TABS: Array<{ id: DrawerTab; label: string }> = [
  { id: 'benchmarks', label: 'Latency Lab' },
  { id: 'genmc', label: 'GenMC P0982R1' },
  { id: 'proofs', label: 'Proof Explorer' },
  { id: 'quickstart', label: '60s Quickstart' },
  { id: 'licensing', label: 'Licensing' },
];

export default function ExperienceShell() {
  const stageRef = useRef<HTMLDivElement>(null);
  const worldRef = useRef<OctulipWorldController | null>(null);
  const drawerScrollRef = useRef<HTMLDivElement>(null);

  const [loadPct, setLoadPct] = useState(0);
  const [loaded, setLoaded] = useState(false);
  const [mode, setMode] = useState<WorldMode>('tulip');
  const [activeAct, setActiveAct] = useState(0);
  const [scrollP, setScrollP] = useState(0);
  const [drawerOpen, setDrawerOpen] = useState(false);
  const [drawerTab, setDrawerTab] = useState<DrawerTab>('benchmarks');
  const [drawerProgress, setDrawerProgress] = useState(0);
  const [webglFallback, setWebglFallback] = useState(false);

  // Quick cinematic preloader (0 -> 100 in ~0.75s, skipped for reduced-motion)
  useEffect(() => {
    const reduced = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    if (reduced) {
      setLoadPct(100);
      setLoaded(true);
      return;
    }
    const start = performance.now();
    const dur = 680;
    let id = 0;
    const step = (now: number) => {
      const t = Math.min((now - start) / dur, 1);
      setLoadPct(Math.round(t * 100));
      if (t < 1) {
        id = requestAnimationFrame(step);
      } else {
        window.setTimeout(() => setLoaded(true), 120);
      }
    };
    id = requestAnimationFrame(step);
    return () => cancelAnimationFrame(id);
  }, []);

  // Mount persistent 100vw×100vh Three.js GLSL world
  useEffect(() => {
    const el = stageRef.current;
    if (!el) return;

    const world = new OctulipWorldController(el, {
      onWebGLFallback: () => setWebglFallback(true),
      onActChange: (idx) => setActiveAct(idx),
    });
    worldRef.current = world;

    const onScroll = () => {
      const max = Math.max(document.documentElement.scrollHeight - window.innerHeight, 1);
      const p = Math.min(Math.max(window.scrollY / max, 0), 1);
      setScrollP(p);
      world.setScrollProgress(p);

      // Polaris dual-polarity shift in Act 3 (#act-ivory)
      const isIvory = p >= 0.34 && p <= 0.56;
      document.documentElement.setAttribute('data-polarity', isIvory ? 'ivory' : 'obsidian');
    };
    window.addEventListener('scroll', onScroll, { passive: true });
    onScroll();

    // Allow static act CTA buttons to open specific drawer tabs
    const onOpenDrawer = (ev: Event) => {
      const custom = ev as CustomEvent<DrawerTab>;
      if (custom.detail) setDrawerTab(custom.detail);
      setDrawerOpen(true);
    };
    window.addEventListener('octulip:open-drawer', onOpenDrawer);

    const onKey = (ev: KeyboardEvent) => {
      if (ev.key === 'Escape') setDrawerOpen(false);
    };
    window.addEventListener('keydown', onKey);

    return () => {
      window.removeEventListener('scroll', onScroll);
      window.removeEventListener('octulip:open-drawer', onOpenDrawer);
      window.removeEventListener('keydown', onKey);
      world.dispose();
      worldRef.current = null;
    };
  }, []);

  const selectMode = (next: WorldMode) => {
    setMode(next);
    worldRef.current?.setMode(next);
  };

  const scrollToAct = (idx: number) => {
    const target = document.getElementById(ACT_IDS[idx]);
    target?.scrollIntoView({ behavior: 'smooth', block: 'start' });
  };

  const handleDrawerScroll = () => {
    const el = drawerScrollRef.current;
    if (!el) return;
    const max = Math.max(el.scrollHeight - el.clientHeight, 1);
    setDrawerProgress(Math.min(Math.max(el.scrollTop / max, 0), 1));
  };

  // Shrinking monumental wordmark transform (Pivot Maritime DNA)
  const shrink = Math.min(Math.max(scrollP / 0.14, 0), 1);
  const wmScale = 1 - shrink * 0.72;
  const wmTranslateY = shrink * -2;

  return (
    <>
      {/* 1. Boot Preloader Curtain */}
      <div className={`preloader-curtain ${loaded ? 'is-done' : ''}`} aria-hidden={loaded}>
        <div className="flex items-center justify-between font-mono-tech text-xs text-white/60">
          <span>OCTULIP CORE · v2.6.0</span>
          <span>C++26 DETERMINISTIC RUNTIME</span>
        </div>
        <div className="space-y-4">
          <div className="font-display text-6xl md:text-8xl font-semibold tracking-tight font-mono-tech">
            {String(loadPct).padStart(2, '0')}
            <span className="text-[#d4ff3f]">%</span>
          </div>
          <div className="h-[2px] w-full bg-white/10 overflow-hidden">
            <div className="h-full bg-[#d4ff3f] transition-[width] duration-75" style={{ width: `${loadPct}%` }} />
          </div>
        </div>
      </div>

      {/* 2. Fixed Full-Viewport 100vw×100vh 3D World */}
      <div
        ref={stageRef}
        className="fixed inset-0 z-0 w-screen h-screen"
        style={{ background: 'var(--void)' }}
      >
        {webglFallback && (
          <div className="w-full h-full flex items-center justify-center p-10">
            <img
              src="/octulip-core/assets/architecture-dark.svg"
              alt="Octulip Tulip Memory Architecture fallback diagram"
              className="max-w-3xl w-full opacity-80"
            />
          </div>
        )}
      </div>

      {/* 3. Shrinking Monumental Hero Wordmark (Pivot Maritime DNA) */}
      <div
        className="hero-wordmark"
        style={{
          transform: `translate3d(0, ${wmTranslateY}px, 0) scale(${wmScale})`,
        }}
      >
        <span className="hero-wordmark-text">
          <span style={{ color: 'var(--accent)' }}>Octulip</span>{' '}
          <span style={{ color: 'var(--ink)' }}>Core</span>
        </span>
        <span
          className="hero-wordmark-sub font-mono-tech"
          style={{ opacity: Math.max(0, 1 - shrink * 1.6) }}
        >
          C++26 · v2.6.0 · AGPL-3.0
        </span>
      </div>

      {/* 4. Minimal Floating Top-Right Chrome */}
      <div className="fixed top-4 right-4 md:top-5 md:right-6 z-40 flex items-center gap-2">
        <button
          type="button"
          className="hud-btn font-mono-tech"
          onClick={() => {
            setDrawerTab('benchmarks');
            setDrawerOpen(true);
          }}
        >
          Inspect Lab
        </button>
        <a
          href="https://github.com/Fabulous-Samurai/octulip-core"
          className="hud-btn font-mono-tech hidden sm:inline-flex"
        >
          GitHub
        </a>
      </div>

      {/* 5. Right-Edge 6-Tick Vertical Chapter Indicator (Polaris DNA) */}
      <nav className="chapter-rail" aria-label="Chapters">
        {ACT_IDS.map((id, idx) => (
          <button
            key={id}
            type="button"
            className={`chapter-tick ${activeAct === idx ? 'is-active' : ''}`}
            onClick={() => scrollToAct(idx)}
            aria-label={`Jump to chapter ${idx + 1}`}
          />
        ))}
      </nav>

      {/* 6. Bottom-Right Hexagonal 3D Mode Switcher (Pivot Maritime DNA) */}
      <div className="hex-hud" role="group" aria-label="3D Instrument Mode Switcher">
        {MODES.map((m) => {
          const active = mode === m.id;
          return (
            <button
              key={m.id}
              type="button"
              className={`hex-btn ${active ? 'is-active' : ''}`}
              onClick={() => selectMode(m.id)}
              aria-pressed={active}
            >
              <span className="hex-shape">
                <svg className="hex-ring" viewBox="0 0 48 44" aria-hidden="true">
                  <polygon
                    points="12,2 36,2 47,22 36,42 12,42 1,22"
                    fill="none"
                    stroke={active ? 'var(--accent)' : 'var(--border-strong)'}
                    strokeWidth={active ? '2' : '1'}
                  />
                </svg>
                {m.icon}
              </span>
              <span className="hex-label font-mono-tech text-[10px] tracking-wider">{m.label}</span>
            </button>
          );
        })}
      </div>

      {/* 7. Viziom-Inspired Blurred-Slit Inspection Drawer */}
      {drawerOpen && (
        <div className="drawer-backdrop" role="dialog" aria-modal="true" aria-label="Technical inspection drawer">
          <button
            type="button"
            className="drawer-slit"
            onClick={() => setDrawerOpen(false)}
            aria-label="Close inspection drawer"
          >
            <span className="font-mono-tech text-xs text-white/75 tracking-wider">← RETURN TO 3D STAGE</span>
          </button>

          <div className="drawer-pane">
            <div className="drawer-scroll-rail" aria-hidden="true">
              <div
                className="drawer-scroll-bar"
                style={{ height: `${Math.max(8, drawerProgress * 100)}%` }}
              />
            </div>

            <div className="flex flex-wrap items-center justify-between gap-2 px-5 py-4 border-b border-white/10">
              <div className="flex flex-wrap gap-1.5" role="tablist" aria-label="Inspection modules">
                {DRAWER_TABS.map((t) => (
                  <button
                    key={t.id}
                    type="button"
                    role="tab"
                    aria-selected={drawerTab === t.id}
                    className={`aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5 ${drawerTab === t.id ? 'aero-btn-active' : ''}`}
                    onClick={() => setDrawerTab(t.id)}
                  >
                    {t.label}
                  </button>
                ))}
              </div>
              <button
                type="button"
                className="aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5"
                onClick={() => setDrawerOpen(false)}
                aria-label="Close drawer"
              >
                <X size={14} aria-hidden="true" />
                ESC
              </button>
            </div>

            <div
              ref={drawerScrollRef}
              onScroll={handleDrawerScroll}
              className="flex-1 overflow-y-auto p-5 md:p-7 space-y-6"
            >
              {drawerTab === 'benchmarks' && (
                <>
                  <div className="space-y-1">
                    <h2 className="text-2xl font-semibold m-0">Latency &amp; Jitter Lab</h2>
                    <p className="text-sm text-white/65 m-0">
                      Measured Ubuntu 24.04 CI, Core-2 pinned HIL chaos, and bare-metal 16 KiB PetalSwap runs.
                    </p>
                  </div>
                  <BenchmarkLab />
                </>
              )}

              {drawerTab === 'genmc' && (
                <>
                  <div className="space-y-1">
                    <h2 className="text-2xl font-semibold m-0">GenMC v0.20.0 · P0982R1 Release Sequence</h2>
                    <p className="text-sm text-white/65 m-0">
                      Real C++20/RC11 defect caught in 10 executions (0.15 s) inside <code>ChaseLevDeque::pop()</code>.
                    </p>
                  </div>
                  <GenmcTimeline />
                </>
              )}

              {drawerTab === 'proofs' && (
                <>
                  <div className="space-y-1">
                    <h2 className="text-2xl font-semibold m-0">Formal Verification Manifest</h2>
                    <p className="text-sm text-white/65 m-0">
                      Generated directly from <code>verify/lean4/OctulipCore/*.lean</code> at build time.
                    </p>
                  </div>
                  <ProofExplorer />
                </>
              )}

              {drawerTab === 'quickstart' && (
                <>
                  <div className="space-y-1">
                    <h2 className="text-2xl font-semibold m-0">Reproduce in 60 Seconds</h2>
                    <p className="text-sm text-white/65 m-0">
                      Header-only CMake, vcpkg overlay, MCAP/Perfetto exporter, and bare-metal PREEMPT_RT harness.
                    </p>
                  </div>
                  <QuickstartTerminal />
                </>
              )}

              {drawerTab === 'licensing' && (
                <div className="space-y-4">
                  <h2 className="text-2xl font-semibold m-0">Dual Licensing &amp; Commercial Options</h2>
                  <p className="text-sm text-white/70 max-w-2xl m-0">
                    <code>octulip-core</code> is open source under <strong>GNU AGPLv3</strong>. Commercial licenses, Air-Gapped Enterprise LTS, and DO-178C / ISO 26262 Verification Evidence Packs are available for closed-source deployments.
                  </p>
                  <div className="grid grid-cols-1 md:grid-cols-2 gap-3 pt-2">
                    <div className="aero-panel p-4 space-y-1.5">
                      <div className="font-semibold text-sm">Open-Core (GNU AGPLv3)</div>
                      <p className="text-xs text-white/65 m-0">Full runtime, SHM IPC, FlightTelemetry, MCAP/Perfetto, Arrow bridge, and all open-core Lean 4 / TLA+ / GenMC proofs.</p>
                    </div>
                    <div className="aero-panel p-4 space-y-1.5">
                      <div className="font-semibold text-sm">Commercial Dev / OEM</div>
                      <p className="text-xs text-white/65 m-0">Closed-source embedding in robotics, defense, aerospace, HFT, and edge-AI products without AGPLv3 copyleft.</p>
                    </div>
                    <div className="aero-panel p-4 space-y-1.5">
                      <div className="font-semibold text-sm">Air-Gapped Enterprise LTS</div>
                      <p className="text-xs text-white/65 m-0">Pinned LTS releases, offline SBOM deliverables, and priority security patches.</p>
                    </div>
                    <div className="aero-panel p-4 space-y-1.5">
                      <div className="font-semibold text-sm">Verification Evidence Pack</div>
                      <p className="text-xs text-white/65 m-0">Traceability dossier spanning Lean 4, TLA+/TLC2, GenMC RC11, Clang 20 RTSan, CodeQL, and SLSA provenance.</p>
                    </div>
                  </div>
                  <div className="pt-2 flex flex-wrap gap-3 items-center font-mono-tech text-xs text-white/70">
                    <span>Contact: Efe Sevil · 152120231067@ogrenci.ogu.edu.tr</span>
                    <a
                      href="https://github.com/Fabulous-Samurai/octulip-core/blob/master/COMMERCIAL_LICENSE.md"
                      className="text-[#d4ff3f] underline"
                    >
                      COMMERCIAL_LICENSE.md
                    </a>
                  </div>
                </div>
              )}
            </div>
          </div>
        </div>
      )}
    </>
  );
}
