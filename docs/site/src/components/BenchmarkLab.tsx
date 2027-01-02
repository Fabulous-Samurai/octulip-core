import React, { useMemo, useState } from 'react';

type DatasetId = 'shm-ipc' | 'petal-16k' | 'hil-calm' | 'hil-churn';

interface SeriesRow {
  label: string;
  tag: string;
  isOctulip?: boolean;
  allocs?: string;
  values: number[]; // Strictly measured README.md quantiles only — zero interpolation
}

interface DatasetSpec {
  id: DatasetId;
  tabLabel: string;
  title: string;
  environment: string;
  quantiles: string[];
  domainNs: [number, number];
  ticksNs: number[];
  heroValue: string;
  heroCompare: string;
  heroRatio: string;
  reproCmd: string;
  rows: SeriesRow[];
}

const DATASETS: DatasetSpec[] = [
  {
    id: 'shm-ipc',
    tabLabel: 'SHM Zero-Copy IPC',
    title: 'Cross-Process Shared-Memory Latency (ns)',
    environment: 'GitHub Actions CI #53190811844 · AMD EPYC 9V74 · Ubuntu 24.04 · 10,000 samples',
    quantiles: ['p50', 'p99', 'p99.9'],
    domainNs: [200, 130_000],
    ticksNs: [250, 1_000, 5_000, 20_000, 100_000],
    heroValue: '321 ns',
    heroCompare: 'vs. 35,582 ns (rmw_fastrtps_cpp p50)',
    heroRatio: '110.8× faster',
    reproCmd: 'ctest --test-dir build -R ipc_bench --output-on-failure',
    rows: [
      { label: 'Octulip SHM Zero-Copy', tag: '0 allocs', isOctulip: true, allocs: '0', values: [321, 360, 380] },
      { label: 'iceoryx2 v0.11.0', tag: '0 allocs', allocs: '0', values: [1252, 1382, 10415] },
      { label: 'Serialized MutexCopy', tag: '10K allocs', allocs: '10,000', values: [1863, 4707, 14562] },
      { label: 'rmw_zenoh_cpp', tag: '10K allocs', allocs: '10,000', values: [24296, 36885, 64465] },
      { label: 'rmw_fastrtps_cpp', tag: '10K allocs', allocs: '10,000', values: [35582, 48121, 97975] },
    ],
  },
  {
    id: 'petal-16k',
    tabLabel: '16 KiB PetalSwap',
    title: '16 KiB Cross-Core Slot Exchange (ns)',
    environment: '1,000,000 iterations · Intel Core Ultra 7 255U · Pinned threads',
    quantiles: ['p50', 'p99', 'p99.9', 'p99.99'],
    domainNs: [15, 8_000],
    ticksNs: [20, 50, 100, 500, 1_000, 5_000],
    heroValue: '29.1 ns',
    heroCompare: 'vs. 491.1 ns (mimalloc v3.7.2 p99.9)',
    heroRatio: '16.9× tighter tail',
    reproCmd: './build/octulip_petal_swap_bench --iters 1000000',
    rows: [
      { label: 'Octulip SpscTulipSupervisor', tag: '0 RMW', isOctulip: true, values: [22.7, 23.6, 29.1, 182.3] },
      { label: 'mimalloc v3.7.2 cross-core', tag: 'malloc/free', values: [92.5, 379.3, 491.1, 5217.6] },
    ],
  },
  {
    id: 'hil-calm',
    tabLabel: 'HIL Calm',
    title: '1 kHz Closed-Loop Control Latency — Calm (ns)',
    environment: 'Core-2 pinned · n = 43 measured windows · 1.0 ms deadline budget',
    quantiles: ['p50', 'p99'],
    domainNs: [200, 20_000],
    ticksNs: [250, 500, 1_000, 5_000, 10_000, 20_000],
    heroValue: '5.4 µs',
    heroCompare: 'vs. 9.7 µs (Ghost Mutex p99)',
    heroRatio: '1.80× tighter p99',
    reproCmd: './build/octulip_hil_bench --profile calm --core 2',
    rows: [
      { label: 'Octulip SpscTulip', tag: 'lock-free', isOctulip: true, values: [800, 5400] },
      { label: 'Ghost Mutex Baseline', tag: 'mutex', values: [700, 9700] },
    ],
  },
  {
    id: 'hil-churn',
    tabLabel: 'HIL Allocator Churn',
    title: '1 kHz Closed-Loop Control Latency — Core-4 Churn (ns)',
    environment: 'Core-2 pinned / Core-4 allocator churn · n = 47 measured windows',
    quantiles: ['p50', 'p99'],
    domainNs: [200, 25_000],
    ticksNs: [250, 500, 1_000, 5_000, 10_000, 20_000],
    heroValue: '4.7 µs',
    heroCompare: 'vs. 14.0 µs (Ghost Mutex p99)',
    heroRatio: '2.98× tighter p99',
    reproCmd: './build/octulip_hil_bench --profile churn --core 2 --churn-core 4',
    rows: [
      { label: 'Octulip SpscTulip', tag: 'lock-free', isOctulip: true, values: [400, 4700] },
      { label: 'Ghost Mutex Baseline', tag: 'mutex', values: [800, 14000] },
    ],
  },
];

function formatNs(ns: number): string {
  if (ns >= 1000) {
    const us = ns / 1000;
    return `${us >= 10 ? us.toFixed(1) : us.toFixed(2)} µs`;
  }
  return Number.isInteger(ns) ? `${ns} ns` : `${ns.toFixed(1)} ns`;
}

function logPos(val: number, min: number, max: number, left: number, width: number): number {
  const lMin = Math.log10(min);
  const lMax = Math.log10(max);
  const t = Math.max(0, Math.min(1, (Math.log10(val) - lMin) / (lMax - lMin)));
  return left + t * width;
}

export default function BenchmarkLab() {
  const [activeId, setActiveId] = useState<DatasetId>('shm-ipc');

  const spec = useMemo(
    () => DATASETS.find((d) => d.id === activeId) ?? DATASETS[0],
    [activeId],
  );

  // SVG Caliper Geometry (Tufte horizontal log10 ruler)
  const svgW = 760;
  const labelW = 216;
  const padR = 92;
  const trackW = svgW - labelW - padR;
  const rowH = 52;
  const headerH = 38;
  const svgH = headerH + spec.rows.length * rowH + 16;

  return (
    <div className="specimen-panel p-5 md:p-8" data-surface="paper">
      {/* Dataset Segmented Control */}
      <div
        className="flex flex-wrap gap-2 pb-6 border-b border-[var(--border)]"
        role="tablist"
        aria-label="Latency benchmark datasets"
      >
        {DATASETS.map((d) => (
          <button
            key={d.id}
            type="button"
            role="tab"
            aria-selected={activeId === d.id}
            className="btn-chip"
            onClick={() => setActiveId(d.id)}
          >
            {d.tabLabel}
          </button>
        ))}
      </div>

      {/* Single Hero Callout Row */}
      <div className="grid grid-cols-1 md:grid-cols-12 gap-6 py-6 border-b border-[var(--border)] items-end">
        <div className="md:col-span-7">
          <h3 className="text-xl font-semibold text-[var(--ink)]">{spec.title}</h3>
          <p className="mt-1 font-mono-tech text-xs text-[var(--ink-muted)]">{spec.environment}</p>
        </div>
        <div className="md:col-span-5 md:text-right">
          <div className="font-mono-tech text-3xl md:text-4xl font-semibold text-[var(--accent)] tabular-nums">
            {spec.heroValue}
          </div>
          <div className="mt-1 font-mono-tech text-xs text-[var(--ink-secondary)]">
            {spec.heroCompare} · <strong className="text-[var(--ink)]">{spec.heroRatio}</strong>
          </div>
        </div>
      </div>

      {/* Shape + Legend (Color-not-alone) */}
      <div className="flex flex-wrap items-center gap-x-6 gap-y-2 pt-5 pb-2 font-mono-tech text-xs text-[var(--ink-secondary)]">
        <span className="inline-flex items-center gap-2">
          <svg width="16" height="12" aria-hidden="true">
            <rect x="0" y="3" width="16" height="6" fill="var(--accent-solid)" rx="1" />
          </svg>
          p50 median (bar)
        </span>
        <span className="inline-flex items-center gap-2">
          <svg width="14" height="14" aria-hidden="true">
            <circle cx="7" cy="7" r="4.5" fill="var(--surface)" stroke="var(--ink)" strokeWidth="2" />
          </svg>
          p99 (hollow ring)
        </span>
        {spec.quantiles.includes('p99.9') && (
          <span className="inline-flex items-center gap-2">
            <svg width="14" height="14" aria-hidden="true">
              <polygon points="7,1 13,7 7,13 1,7" fill="var(--signal-warn)" />
            </svg>
            p99.9 (diamond)
          </span>
        )}
        {spec.quantiles.includes('p99.99') && (
          <span className="inline-flex items-center gap-2">
            <svg width="12" height="14" aria-hidden="true">
              <line x1="6" y1="1" x2="6" y2="13" stroke="var(--signal-crit)" strokeWidth="2.5" />
            </svg>
            p99.99 (tick)
          </span>
        )}
        <span className="text-[var(--ink-muted)] ml-auto">log10 scale · lower is better</span>
      </div>

      {/* Horizontal Tufte Caliper Ruler SVG */}
      <div className="overflow-x-auto -mx-1 px-1">
        <svg
          viewBox={`0 0 ${svgW} ${svgH}`}
          className="w-full block"
          role="img"
          aria-label={`${spec.title} log10 caliper chart comparing measured quantiles only`}
        >
          {/* Vertical log10 grid lines & ticks */}
          {spec.ticksNs.map((tick) => {
            const x = logPos(tick, spec.domainNs[0], spec.domainNs[1], labelW, trackW);
            return (
              <g key={tick}>
                <line
                  x1={x}
                  y1={headerH - 8}
                  x2={x}
                  y2={svgH - 8}
                  stroke="var(--border)"
                  strokeDasharray="2 3"
                  strokeWidth="1"
                />
                <text
                  x={x}
                  y={headerH - 16}
                  textAnchor="middle"
                  fill="var(--ink-muted)"
                  fontSize="11"
                  fontFamily="var(--font-mono)"
                >
                  {formatNs(tick)}
                </text>
              </g>
            );
          })}

          {/* Measured Series Tracks */}
          {spec.rows.map((row, rIdx) => {
            const cy = headerH + rIdx * rowH + rowH / 2;
            const p50 = row.values[0];
            const x50 = logPos(p50, spec.domainNs[0], spec.domainNs[1], labelW, trackW);
            const maxVal = row.values[row.values.length - 1];
            const xMax = logPos(maxVal, spec.domainNs[0], spec.domainNs[1], labelW, trackW);

            return (
              <g key={row.label}>
                {rIdx > 0 && (
                  <line
                    x1={0}
                    y1={headerH + rIdx * rowH}
                    x2={svgW}
                    y2={headerH + rIdx * rowH}
                    stroke="var(--border)"
                    strokeWidth="1"
                    opacity="0.6"
                  />
                )}

                {/* Left Label */}
                <text
                  x={0}
                  y={cy - 3}
                  fill={row.isOctulip ? 'var(--accent)' : 'var(--ink)'}
                  fontSize="13"
                  fontWeight={row.isOctulip ? 600 : 500}
                  fontFamily="var(--font-sans)"
                >
                  {row.label}
                </text>
                <text
                  x={0}
                  y={cy + 14}
                  fill="var(--ink-muted)"
                  fontSize="11"
                  fontFamily="var(--font-mono)"
                >
                  {row.tag}
                </text>

                {/* Base hairline track */}
                <line
                  x1={labelW}
                  y1={cy}
                  x2={labelW + trackW}
                  y2={cy}
                  stroke="var(--border)"
                  strokeWidth="1"
                />

                {/* Solid p50 bar */}
                <rect
                  x={labelW}
                  y={cy - 5}
                  width={Math.max(4, x50 - labelW)}
                  height={10}
                  rx="1"
                  fill={row.isOctulip ? 'var(--accent-solid)' : 'var(--ink-secondary)'}
                  opacity={row.isOctulip ? 1 : 0.72}
                />

                {/* Whisker from p50 to highest measured quantile */}
                {xMax > x50 && (
                  <line
                    x1={x50}
                    y1={cy}
                    x2={xMax}
                    y2={cy}
                    stroke={row.isOctulip ? 'var(--accent)' : 'var(--ink-secondary)'}
                    strokeWidth="2"
                  />
                )}

                {/* p99 Hollow Ring */}
                {row.values[1] !== undefined && (
                  <circle
                    cx={logPos(row.values[1], spec.domainNs[0], spec.domainNs[1], labelW, trackW)}
                    cy={cy}
                    r={5}
                    fill="var(--surface)"
                    stroke={row.isOctulip ? 'var(--accent)' : 'var(--ink)'}
                    strokeWidth="2"
                  />
                )}

                {/* p99.9 Diamond */}
                {spec.quantiles[2] === 'p99.9' && row.values[2] !== undefined && (() => {
                  const x = logPos(row.values[2], spec.domainNs[0], spec.domainNs[1], labelW, trackW);
                  return (
                    <polygon
                      points={`${x},${cy - 6} ${x + 6},${cy} ${x},${cy + 6} ${x - 6},${cy}`}
                      fill="var(--signal-warn)"
                      stroke="var(--surface)"
                      strokeWidth="1"
                    />
                  );
                })()}

                {/* p99.99 Tick */}
                {spec.quantiles[3] === 'p99.99' && row.values[3] !== undefined && (() => {
                  const x = logPos(row.values[3], spec.domainNs[0], spec.domainNs[1], labelW, trackW);
                  return (
                    <line
                      x1={x}
                      y1={cy - 9}
                      x2={x}
                      y2={cy + 9}
                      stroke="var(--signal-crit)"
                      strokeWidth="2.5"
                    />
                  );
                })()}

                {/* Right exact numeric readout (p50 → max measured) */}
                <text
                  x={svgW - 4}
                  y={cy + 4}
                  textAnchor="end"
                  fill={row.isOctulip ? 'var(--accent)' : 'var(--ink-secondary)'}
                  fontSize="12"
                  fontWeight={row.isOctulip ? 600 : 400}
                  fontFamily="var(--font-mono)"
                >
                  {formatNs(p50)}
                </text>
              </g>
            );
          })}
        </svg>
      </div>

      {/* Collapsible Raw Audit Table (Zero Excel clutter by default) */}
      <details className="mt-5 pt-4 border-t border-[var(--border)] group">
        <summary className="cursor-pointer font-mono-tech text-xs font-medium text-[var(--ink-secondary)] hover:text-[var(--accent)] min-h-[36px] flex items-center gap-2">
          <span>Inspect Raw Measured Quantiles &amp; Reproduction Command</span>
        </summary>
        <div className="mt-4 overflow-x-auto">
          <table className="w-full text-left border-collapse font-mono-tech text-xs tabular-nums">
            <thead>
              <tr className="border-b border-[var(--border-ui)] text-[var(--ink-secondary)]">
                <th className="py-2 pr-4 font-semibold">Implementation</th>
                {spec.quantiles.map((q) => (
                  <th key={q} className="py-2 px-3 font-semibold text-right">{q}</th>
                ))}
                {spec.rows.some((r) => r.allocs !== undefined) && (
                  <th className="py-2 pl-3 font-semibold text-right">Allocs</th>
                )}
              </tr>
            </thead>
            <tbody>
              {spec.rows.map((r) => (
                <tr key={r.label} className="border-b border-[var(--border)]">
                  <td className={`py-2.5 pr-4 font-sans ${r.isOctulip ? 'font-semibold text-[var(--accent)]' : 'text-[var(--ink)]'}`}>
                    {r.label}
                  </td>
                  {r.values.map((v, idx) => (
                    <td key={spec.quantiles[idx]} className="py-2.5 px-3 text-right text-[var(--ink-secondary)]">
                      {formatNs(v)}
                    </td>
                  ))}
                  {spec.rows.some((x) => x.allocs !== undefined) && (
                    <td className="py-2.5 pl-3 text-right text-[var(--ink-secondary)]">{r.allocs ?? '—'}</td>
                  )}
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 p-3 bg-[var(--surface-subtle)] border border-[var(--border)] rounded-[2px] font-mono-tech text-xs text-[var(--ink)] overflow-x-auto">
            <code>{spec.reproCmd}</code>
          </p>
        </div>
      </details>
    </div>
  );
}
