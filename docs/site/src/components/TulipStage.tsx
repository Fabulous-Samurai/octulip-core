import React, { useEffect, useRef, useState } from 'react';
import {
  TulipSceneController,
  type CameraPreset,
  type ChaosMode,
  type SelectedPetalInfo,
  type ThemeMode,
  type TulipMode,
} from '../lib/tulipScene';

const STAGE_BADGE_COLORS: Record<SelectedPetalInfo['stage'], string> = {
  Feed: 'var(--signal-info)',
  Grain: 'var(--signal-warn)',
  Harvest: 'var(--signal-ok)',
  Stalled: 'var(--signal-crit)',
  'Bridge Leased': 'var(--signal-info)',
};

export default function TulipStage() {
  const hostRef = useRef<HTMLDivElement>(null);
  const ctrlRef = useRef<TulipSceneController | null>(null);

  const [mode, setMode] = useState<TulipMode>('single-owner');
  const [chaos, setChaos] = useState<ChaosMode>('nominal');
  const [preset, setPreset] = useState<CameraPreset>('overview');
  const [selected, setSelected] = useState<SelectedPetalInfo | null>(null);
  const [fallback, setFallback] = useState(false);

  useEffect(() => {
    const el = hostRef.current;
    if (!el) return;

    const controller = new TulipSceneController(el, {
      onSelectPetal: (info) => setSelected(info),
      onWebGLFallback: () => setFallback(true),
    });
    ctrlRef.current = controller;

    const readTheme = (): ThemeMode =>
      document.documentElement.getAttribute('data-theme') === 'light' ? 'light' : 'dark';
    controller.setTheme(readTheme());

    const mo = new MutationObserver(() => controller.setTheme(readTheme()));
    mo.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });

    const onScroll = () => {
      const maxScroll = Math.max(document.documentElement.scrollHeight - window.innerHeight, 1);
      controller.setScrollProgress(window.scrollY / maxScroll);
    };
    window.addEventListener('scroll', onScroll, { passive: true });
    onScroll();

    return () => {
      window.removeEventListener('scroll', onScroll);
      mo.disconnect();
      controller.dispose();
      ctrlRef.current = null;
    };
  }, []);

  const handleMode = (next: TulipMode) => {
    setMode(next);
    ctrlRef.current?.setMode(next);
  };

  const handleChaos = (next: ChaosMode) => {
    setChaos(next);
    ctrlRef.current?.setChaos(next);
  };

  const handlePreset = (next: CameraPreset) => {
    setPreset(next);
    ctrlRef.current?.setCameraPreset(next);
  };

  return (
    <div className="relative w-full h-[460px] md:h-[560px] aero-panel overflow-hidden">
      {fallback ? (
        <div className="flex items-center justify-center w-full h-full p-6">
          <img
            src="/octulip-core/assets/architecture-dark.svg"
            alt="Static fallback diagram of Octulip Dual-Cubical Q3 Tulip Memory Architecture"
            className="max-w-full max-h-full"
          />
        </div>
      ) : (
        <div ref={hostRef} className="w-full h-full" />
      )}

      {/* Top-left compact telemetry readout */}
      <div className="pointer-events-none absolute top-3 left-3 flex flex-wrap gap-2">
        <span className="aero-panel-translucent px-2.5 py-1 text-[11px] font-mono-tech text-[var(--ink-soft)]">
          Q3 GRAPH · 8 POOLS · 24×16 KiB PETALS
        </span>
        <span
          className="aero-panel-translucent px-2.5 py-1 text-[11px] font-mono-tech"
          style={{
            color:
              chaos === 'nominal'
                ? 'var(--signal-ok)'
                : chaos === 'harvest-stall'
                  ? 'var(--signal-crit)'
                  : 'var(--signal-warn)',
          }}
        >
          {chaos === 'nominal'
            ? mode === 'single-owner'
              ? 'MODE: 0-RMW SPSC'
              : 'MODE: Q3 CAS SWAP'
            : chaos === 'harvest-stall'
              ? 'CHAOS: HARVEST STALL'
              : 'CHAOS: BRIDGE STORM'}
        </span>
      </div>

      {/* Hover / click petal inspector */}
      {selected && (
        <div
          className="absolute top-3 right-3 aero-panel-translucent p-3 text-xs font-mono-tech min-w-[200px]"
          aria-live="polite"
        >
          <div className="flex items-center justify-between gap-3 mb-1.5">
            <span className="text-[var(--ink)] font-semibold">
              Pool {selected.poolId} · Petal {selected.slotId}
            </span>
            <span style={{ color: STAGE_BADGE_COLORS[selected.stage] }}>{selected.stage}</span>
          </div>
          <div className="text-[var(--ink-muted)] space-y-0.5">
            <div>Offset: {selected.offsetHex}</div>
            <div>Page: {selected.pageSizeKb} KiB ({selected.alignmentBytes}B align)</div>
            <div>Cycle RMW: {selected.rmwCount} LOCK CMPXCHG</div>
          </div>
        </div>
      )}

      {/* Bottom interactive switchboard */}
      <div className="absolute bottom-3 left-3 right-3 flex flex-wrap items-center justify-between gap-2">
        <div className="flex flex-wrap items-center gap-1.5" role="group" aria-label="Supervisor mode">
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2.5 ${mode === 'single-owner' ? 'aero-btn-active' : ''}`}
            onClick={() => handleMode('single-owner')}
          >
            SingleOwner (0-RMW)
          </button>
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2.5 ${mode === 'multi-owner' ? 'aero-btn-active' : ''}`}
            onClick={() => handleMode('multi-owner')}
          >
            MultiOwner (Q3 CAS)
          </button>
        </div>

        <div className="flex flex-wrap items-center gap-1.5" role="group" aria-label="Chaos Switchboard">
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2.5 ${chaos === 'nominal' ? 'aero-btn-active' : ''}`}
            onClick={() => handleChaos('nominal')}
          >
            Nominal
          </button>
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2.5 ${chaos === 'harvest-stall' ? 'aero-btn-crit' : ''}`}
            onClick={() => handleChaos('harvest-stall')}
          >
            Harvest Stall
          </button>
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2.5 ${chaos === 'bridge-storm' ? 'aero-btn-crit' : ''}`}
            onClick={() => handleChaos('bridge-storm')}
          >
            Bridge Storm
          </button>
        </div>

        <div className="hidden lg:flex items-center gap-1.5" role="group" aria-label="Camera presets">
          {(['overview', 'single-tulip', 'xor-bridge'] as CameraPreset[]).map((p) => (
            <button
              key={p}
              type="button"
              className={`aero-btn font-mono-tech text-[11px] !min-h-[30px] !px-2 ${preset === p ? 'aero-btn-active' : ''}`}
              onClick={() => handlePreset(p)}
            >
              {p === 'overview' ? 'Q3' : p === 'single-tulip' ? 'Tulip' : 'Bridge'}
            </button>
          ))}
        </div>
      </div>
    </div>
  );
}
