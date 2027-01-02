import React, { useEffect, useRef, useState } from 'react';
import { Pause, Play, Zap } from 'lucide-react';
import { getOctulipWasm } from '../lib/octulipWasm';

const HISTORY_LEN = 240;

const PETAL_META: Record<number, { glyph: string; label: string; border: string; bg: string; fg: string }> = {
  0: { glyph: '·', label: 'IDLE', border: 'dashed', bg: 'var(--surface)', fg: 'var(--ink-muted)' },
  1: { glyph: 'F', label: 'FEED', border: 'solid', bg: 'var(--accent-tint)', fg: 'var(--accent)' },
  2: { glyph: 'G', label: 'GRAIN', border: 'solid', bg: 'var(--signal-ok-bg)', fg: 'var(--signal-ok)' },
  3: { glyph: 'H', label: 'HARVEST', border: 'solid', bg: 'var(--signal-warn-bg)', fg: 'var(--signal-warn)' },
};

export default function WasmKernelLab() {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const wrapRef = useRef<HTMLDivElement | null>(null);
  // Zero-allocation circular buffer for oscilloscope trace
  const ringRef = useRef<Float64Array>(new Float64Array(HISTORY_LEN));
  const cursorRef = useRef<number>(0);

  const [ready, setReady] = useState(false);
  const [paused, setPaused] = useState(false);
  const [batchIters, setBatchIters] = useState(4000);
  const [chaos, setChaos] = useState(15);
  const [q3Enabled, setQ3Enabled] = useState(true);
  const [stats, setStats] = useState({
    binaryBytes: 3016,
    totalSwaps: 0,
    totalQ3Hops: 0,
    nsPerSwap: 22.7,
    mSwapsPerSec: 0,
    petalStates: new Uint32Array(24),
  });

  useEffect(() => {
    const wasm = getOctulipWasm();
    const reduced = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    setPaused(reduced);

    let active = true;
    let visible = true;
    let rafId = 0;
    let lastStepMs = 0;
    let lastUiMs = 0;

    wasm.init().then((ok) => {
      if (!active || !ok) return;
      setReady(true);
      const snap = wasm.getSnapshot();
      for (let i = 0; i < HISTORY_LEN; i++) {
        ringRef.current[i] = snap.waveform[i % snap.waveform.length] || 0.25;
      }
      setStats({
        binaryBytes: snap.binaryBytes,
        totalSwaps: snap.totalSwaps,
        totalQ3Hops: snap.totalQ3Hops,
        nsPerSwap: snap.nsPerSwap,
        mSwapsPerSec: snap.mSwapsPerSec,
        petalStates: new Uint32Array(snap.petalStates),
      });
    });

    const observer = new IntersectionObserver(
      (entries) => {
        visible = entries[0]?.isIntersecting ?? true;
      },
      { threshold: 0.05 },
    );
    if (wrapRef.current) observer.observe(wrapRef.current);

    const drawOscilloscope = () => {
      const canvas = canvasRef.current;
      if (!canvas) return;
      const ctx = canvas.getContext('2d');
      if (!ctx) return;
      const w = canvas.width;
      const h = canvas.height;
      const buf = ringRef.current;
      const head = cursorRef.current;

      ctx.fillStyle = '#0B0D12';
      ctx.fillRect(0, 0, w, h);

      // Hairline reference grid
      ctx.strokeStyle = '#272E3D';
      ctx.lineWidth = 1;
      for (let g = 1; g < 4; g++) {
        const y = (h / 4) * g;
        ctx.beginPath();
        ctx.moveTo(0, y);
        ctx.lineTo(w, y);
        ctx.stroke();
      }
      for (let g = 1; g < 6; g++) {
        const x = (w / 6) * g;
        ctx.beginPath();
        ctx.moveTo(x, 0);
        ctx.lineTo(x, h);
        ctx.stroke();
      }

      // Trace line (crisp cobalt-white phosphor)
      ctx.strokeStyle = '#7FA3FF';
      ctx.lineWidth = 2;
      ctx.beginPath();
      for (let i = 0; i < HISTORY_LEN; i++) {
        const sample = buf[(head + i) % HISTORY_LEN];
        const clamped = Math.max(0.02, Math.min(0.98, sample));
        const x = (i / (HISTORY_LEN - 1)) * w;
        const y = h - clamped * (h - 16) - 8;
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();
    };

    const tick = (now: number) => {
      if (!active) return;
      rafId = requestAnimationFrame(tick);
      if (document.hidden || !visible) return;

      if (!paused && wasm.isReady() && now - lastStepMs >= 50) {
        lastStepMs = now;
        const snap = wasm.step(wasm.batchIterations, wasm.chaosLevel, wasm.q3Enabled);
        const wSample = snap.waveform[snap.waveCursor % snap.waveform.length] ?? 0.3;
        ringRef.current[cursorRef.current] = Math.min(0.95, Math.max(0.08, 0.25 + wSample * 0.55));
        cursorRef.current = (cursorRef.current + 1) % HISTORY_LEN;
        drawOscilloscope();

        if (now - lastUiMs >= 200) {
          lastUiMs = now;
          setStats({
            binaryBytes: snap.binaryBytes,
            totalSwaps: snap.totalSwaps,
            totalQ3Hops: snap.totalQ3Hops,
            nsPerSwap: snap.nsPerSwap,
            mSwapsPerSec: snap.mSwapsPerSec,
            petalStates: new Uint32Array(snap.petalStates),
          });
        }
      }
    };

    drawOscilloscope();
    rafId = requestAnimationFrame(tick);

    return () => {
      active = false;
      cancelAnimationFrame(rafId);
      observer.disconnect();
    };
  }, [paused]);

  const handleBurst = () => {
    const wasm = getOctulipWasm();
    if (!wasm.isReady()) return;
    const snap = wasm.burst(250_000);
    ringRef.current[cursorRef.current] = 0.92;
    cursorRef.current = (cursorRef.current + 1) % HISTORY_LEN;
    setStats({
      binaryBytes: snap.binaryBytes,
      totalSwaps: snap.totalSwaps,
      totalQ3Hops: snap.totalQ3Hops,
      nsPerSwap: snap.nsPerSwap,
      mSwapsPerSec: snap.mSwapsPerSec,
      petalStates: new Uint32Array(snap.petalStates),
    });
    window.dispatchEvent(new CustomEvent('octulip:stage-signal', { detail: 'wasm-burst' }));
  };

  const updateBatch = (val: number) => {
    setBatchIters(val);
    getOctulipWasm().batchIterations = val;
  };

  const updateChaos = (val: number) => {
    setChaos(val);
    getOctulipWasm().chaosLevel = val;
  };

  const toggleQ3 = () => {
    const next = !q3Enabled;
    setQ3Enabled(next);
    getOctulipWasm().q3Enabled = next;
  };

  return (
    <div ref={wrapRef} className="specimen-panel p-5 md:p-8" data-surface="paper">
      <div className="flex flex-wrap items-center justify-between gap-4 pb-6 border-b border-[var(--border)]">
        <div>
          <span className="section-eyebrow">Live Browser Kernel · SIMD128 WebAssembly</span>
          <h3 className="mt-1 text-xl font-semibold text-[var(--ink)]">
            octulip_core.wasm ({stats.binaryBytes.toLocaleString('en-US')}&nbsp;B freestanding C++26)
          </h3>
        </div>
        <div className="flex flex-wrap items-center gap-2">
          <button
            type="button"
            className="btn-secondary"
            onClick={() => setPaused((p) => !p)}
            aria-pressed={paused}
          >
            {paused ? <Play size={14} aria-hidden="true" /> : <Pause size={14} aria-hidden="true" />}
            <span>{paused ? 'Resume' : 'Pause'}</span>
          </button>
          <button type="button" className="btn-primary" onClick={handleBurst} disabled={!ready}>
            <Zap size={14} aria-hidden="true" />
            <span>Burst 250K Swaps</span>
          </button>
        </div>
      </div>

      {/* Live Numeric Readout Strip */}
      <div className="grid grid-cols-2 lg:grid-cols-4 gap-4 py-5 border-b border-[var(--border)]">
        <div>
          <div className="font-mono-tech text-xs text-[var(--ink-muted)]">Total Swaps</div>
          <div className="mt-1 font-mono-tech text-xl font-semibold text-[var(--ink)] tabular-nums">
            {stats.totalSwaps.toLocaleString('en-US')}
          </div>
        </div>
        <div>
          <div className="font-mono-tech text-xs text-[var(--ink-muted)]">Q3 XOR Hops</div>
          <div className="mt-1 font-mono-tech text-xl font-semibold text-[var(--ink)] tabular-nums">
            {stats.totalQ3Hops.toLocaleString('en-US')}
          </div>
        </div>
        <div>
          <div className="font-mono-tech text-xs text-[var(--ink-muted)]">Measured Cost</div>
          <div className="mt-1 font-mono-tech text-xl font-semibold text-[var(--accent)] tabular-nums">
            {stats.nsPerSwap.toFixed(1)} ns/swap
          </div>
        </div>
        <div>
          <div className="font-mono-tech text-xs text-[var(--ink-muted)]">Throughput</div>
          <div className="mt-1 font-mono-tech text-xl font-semibold text-[var(--ink)] tabular-nums">
            {stats.mSwapsPerSec.toFixed(1)} M/s
          </div>
        </div>
      </div>

      {/* Framed Cryo Oscilloscope + Accessible 8×3 Petal Matrix */}
      <div className="mt-6 grid grid-cols-1 lg:grid-cols-12 gap-6 items-start">
        <div className="lg:col-span-7" data-surface="cryo">
          <div className="border border-[var(--border)] rounded-[2px] bg-[var(--bg)] overflow-hidden">
            <div className="px-3 py-2 border-b border-[var(--border)] flex items-center justify-between font-mono-tech text-xs text-[var(--ink-secondary)]">
              <span>Zero-Alloc Float64Array(240) Oscilloscope</span>
              <span className="shrink-0 whitespace-nowrap" style={{ color: ready ? 'var(--signal-ok)' : 'var(--accent)' }}>
                {ready ? (paused ? 'PAUSED' : 'LIVE rAF') : 'LOADING…'}
              </span>
            </div>
            <canvas
              ref={canvasRef}
              width={640}
              height={196}
              className="w-full h-[180px] block"
              aria-label="Live oscilloscope trace of WASM PetalSwap kernel activity"
            />
          </div>
        </div>

        {/* 8×3 24-Petal Matrix (Glyph + Border + Label — Never color-alone) */}
        <div className="lg:col-span-5">
          <div className="flex flex-wrap items-center justify-between gap-2 mb-2 font-mono-tech text-xs text-[var(--ink-secondary)]">
            <span>24 Petals (8 pools × 3)</span>
            <span>· IDLE · F FEED · G GRAIN · H HARVEST</span>
          </div>
          <div
            className="grid grid-cols-6 gap-2"
            role="list"
            aria-label="Live state of 24 triple-buffered memory petals"
          >
            {Array.from({ length: 24 }).map((_, i) => {
              const code = stats.petalStates[i] & 3;
              const meta = PETAL_META[code] ?? PETAL_META[0];
              return (
                <div
                  key={i}
                  role="listitem"
                  title={`Pool ${Math.floor(i / 3)} Petal ${i % 3}: ${meta.label}`}
                  className="h-[40px] flex items-center justify-center rounded-[2px] font-mono-tech text-xs font-semibold tabular-nums"
                  style={{
                    backgroundColor: meta.bg,
                    color: meta.fg,
                    borderWidth: '1px',
                    borderStyle: meta.border,
                    borderColor: meta.fg,
                  }}
                >
                  {meta.glyph}
                </div>
              );
            })}
          </div>
        </div>
      </div>

      {/* Accessible Controls */}
      <div className="mt-6 pt-5 border-t border-[var(--border)] grid grid-cols-1 md:grid-cols-3 gap-6 items-end">
        <div>
          <label htmlFor="wasm-batch" className="block font-mono-tech text-xs text-[var(--ink-secondary)]">
            Batch Size: <strong className="text-[var(--ink)] tabular-nums">{batchIters.toLocaleString('en-US')}</strong> iters
          </label>
          <input
            id="wasm-batch"
            type="range"
            min={1000}
            max={25000}
            step={1000}
            value={batchIters}
            onChange={(e) => updateBatch(Number(e.target.value))}
            className="swiss-range"
          />
        </div>

        <div>
          <label htmlFor="wasm-chaos" className="block font-mono-tech text-xs text-[var(--ink-secondary)]">
            Contention Chaos: <strong className="text-[var(--ink)] tabular-nums">{chaos}%</strong>
          </label>
          <input
            id="wasm-chaos"
            type="range"
            min={0}
            max={100}
            step={5}
            value={chaos}
            onChange={(e) => updateChaos(Number(e.target.value))}
            className="swiss-range"
          />
        </div>

        <div className="flex md:justify-end">
          <button
            type="button"
            className="btn-chip w-full md:w-auto whitespace-nowrap"
            aria-pressed={q3Enabled}
            onClick={toggleQ3}
          >
            Q3 Routing: {q3Enabled ? 'ON' : 'OFF'}
          </button>
        </div>
      </div>
    </div>
  );
}
