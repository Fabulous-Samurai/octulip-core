import React, { useEffect, useMemo, useRef, useState } from 'react';
import { scaleLog, scaleLinear } from 'd3-scale';
import uPlot from 'uplot';

type ScenarioId = 'shm-ipc' | 'hil-calm' | 'hil-churn' | 'petal-16k';

interface BarEntry {
  label: string;
  sub: string;
  p50Ns: number;
  p99Ns?: number;
  p999Ns?: number;
  allocs?: string;
  isOctulip?: boolean;
  ratio?: string;
}

const SCENARIOS: Record<
  ScenarioId,
  {
    title: string;
    subtitle: string;
    source: string;
    unit: 'ns' | 'us';
    bars: BarEntry[];
    waveTitle: string;
    octSeries: number[];
    ghostSeries: number[];
    baselineLabel: string;
  }
> = {
  'shm-ipc': {
    title: 'SHM Zero-Copy IPC (Ubuntu 24.04 CI)',
    subtitle: 'AMD EPYC 9V74 · 5,000 iterations · 250 warmup · Run #53190811844',
    source: 'README.md §6 · .github/workflows/ros2-stackc-bench.yml',
    unit: 'ns',
    bars: [
      { label: 'Octulip SHM ZeroCopy', sub: 'lock-free SPSC / Seqlock', p50Ns: 321, p99Ns: 360, p999Ns: 380, allocs: '0', isOctulip: true, ratio: '1.0×' },
      { label: 'iceoryx2 v0.11.0', sub: 'Rust zero-copy IPC', p50Ns: 1252, p99Ns: 1382, p999Ns: 10415, allocs: '0', ratio: '3.9×' },
      { label: 'Serialized MutexCopy', sub: 'mutex + memcpy baseline', p50Ns: 1863, p99Ns: 4707, p999Ns: 14562, allocs: '10,000', ratio: '5.8×' },
      { label: 'ROS 2 rmw_zenoh_cpp', sub: 'Jazzy middleware', p50Ns: 24296, p99Ns: 36885, p999Ns: 64465, allocs: '10,000', ratio: '75.7×' },
      { label: 'ROS 2 rmw_fastrtps_cpp', sub: 'Jazzy DDS middleware', p50Ns: 35582, p99Ns: 48121, p999Ns: 97975, allocs: '10,000', ratio: '110.8×' },
    ],
    waveTitle: 'Verified percentile envelope (p50 → p99 → p99.9, ns)',
    octSeries: [321, 330, 340, 360, 372, 380],
    ghostSeries: [1252, 1270, 1292, 1382, 1412, 10415],
    baselineLabel: 'iceoryx2 v0.11.0',
  },
  'hil-calm': {
    title: 'Core-2 Pinned Live HIL — CALM',
    subtitle: 'HIL_CORE=2 · Zero-strawman symmetric alternating tick · n=43',
    source: 'README.md §6 · examples/flight_console/',
    unit: 'us',
    bars: [
      { label: 'Octulip (p50)', sub: 'Core 2 pinned', p50Ns: 800, p99Ns: 5400, isOctulip: true, ratio: '1.80× tighter p99' },
      { label: 'Ghost Baseline (p50)', sub: 'Symmetric mutex baseline', p50Ns: 700, p99Ns: 9700, ratio: 'p99 9.7 µs' },
    ],
    waveTitle: 'CALM percentile profile (p50 vs p99, ns)',
    octSeries: [800, 1200, 2100, 3400, 4600, 5400],
    ghostSeries: [700, 1500, 3200, 5600, 7800, 9700],
    baselineLabel: 'Ghost Baseline',
  },
  'hil-churn': {
    title: 'Core-2 Pinned Live HIL — CHURN',
    subtitle: 'HIL_CORE=2 · Chaos isolated on Core 4 · n=47',
    source: 'README.md §6 · examples/flight_console/',
    unit: 'us',
    bars: [
      { label: 'Octulip (p50)', sub: 'Core 2 pinned under Core-4 churn', p50Ns: 400, p99Ns: 4700, isOctulip: true, ratio: '2.00× p50 / 2.98× p99' },
      { label: 'Ghost Baseline (p50)', sub: 'Symmetric mutex baseline', p50Ns: 800, p99Ns: 14000, ratio: 'p99 14.0 µs' },
    ],
    waveTitle: 'CHURN percentile profile (p50 vs p99, ns)',
    octSeries: [400, 700, 1400, 2600, 3800, 4700],
    ghostSeries: [800, 1900, 4600, 8200, 11400, 14000],
    baselineLabel: 'Ghost Baseline',
  },
  'petal-16k': {
    title: '16 KB PetalSwap Handoff (1M Iterations)',
    subtitle: 'Bare-metal Windows · Intel Core Ultra 7 255U · RSS 14,700 KB',
    source: 'README.md §1 · 16 KB UMA page swap',
    unit: 'ns',
    bars: [
      { label: 'Octulip TMA PetalSwap', sub: 'O(1) triple-buffered swap', p50Ns: 22.7, p99Ns: 23.6, p999Ns: 29.1, allocs: '0', isOctulip: true, ratio: '16.9× vs mimalloc p99.9' },
      { label: 'mimalloc v3.7.2 (p99.9)', sub: 'Cross-core alloc/free baseline', p50Ns: 492, allocs: 'per-swap', ratio: '16.9× slower tail' },
    ],
    waveTitle: '16 KB PetalSwap percentile ladder (p50 → p99.99, ns)',
    octSeries: [22.7, 23.0, 23.6, 26.5, 29.1, 182.3],
    ghostSeries: [85, 110, 150, 280, 492, 492],
    baselineLabel: 'mimalloc ref (p99.9)',
  },
};

const fmtNs = (v: number | null | undefined) => {
  if (v == null || !Number.isFinite(v)) return '—';
  if (v >= 1000) return `${(v / 1000).toFixed(1)} µs`;
  return v < 100 ? `${v.toFixed(1)} ns` : `${Math.round(v).toLocaleString('en-US')} ns`;
};

export default function BenchmarkLab() {
  const [scenario, setScenario] = useState<ScenarioId>('shm-ipc');
  const [useLog, setUseLog] = useState(true);
  const chartHostRef = useRef<HTMLDivElement>(null);
  const uplotRef = useRef<uPlot | null>(null);

  const data = SCENARIOS[scenario];

  const domain = useMemo(() => {
    const vals = data.bars.flatMap((b) => [b.p50Ns, b.p99Ns ?? b.p50Ns]);
    const min = useLog ? Math.max(10, Math.min(...vals) * 0.6) : 0;
    const max = Math.max(...vals) * 1.18;
    return [min, max] as [number, number];
  }, [data, useLog]);

  const widthPct = (val: number) => {
    if (useLog) {
      const s = scaleLog().domain(domain).range([4, 100]).clamp(true);
      return `${s(Math.max(val, domain[0])).toFixed(1)}%`;
    }
    const s = scaleLinear().domain(domain).range([2, 100]).clamp(true);
    return `${s(val).toFixed(1)}%`;
  };

  useEffect(() => {
    const host = chartHostRef.current;
    if (!host) return;

    uplotRef.current?.destroy();
    const isDark = document.documentElement.getAttribute('data-theme') !== 'light';
    const axisStroke = isDark ? '#8894a3' : '#5b6472';
    const gridStroke = isDark ? 'rgba(148,163,184,0.12)' : 'rgba(17,24,39,0.1)';
    const octStroke = isDark ? '#2ec486' : '#15803d';
    const ghostStroke = isDark ? '#d9964f' : '#b45309';

    const xs = [0, 1, 2, 3, 4, 5];
    const xLabels = ['p50', 'p75', 'p90', 'p99', 'p99.5', 'p99.9'];
    const plotData: uPlot.AlignedData = [xs, data.octSeries, data.ghostSeries];

    const opts: uPlot.Options = {
      width: Math.max(host.clientWidth, 300),
      height: 220,
      scales: {
        x: { time: false },
        y: { distr: useLog ? 3 : 1 },
      },
      axes: [
        {
          stroke: axisStroke,
          grid: { stroke: gridStroke },
          values: (_u, vals) => vals.map((v) => xLabels[v] ?? ''),
        },
        {
          stroke: axisStroke,
          grid: { stroke: gridStroke },
          size: 62,
          values: (_u, vals) => vals.map((v) => fmtNs(v)),
        },
      ],
      series: [
        {},
        {
          label: 'Octulip',
          stroke: octStroke,
          width: 2.2,
          fill: isDark ? 'rgba(46,196,134,0.14)' : 'rgba(21,128,61,0.12)',
        },
        {
          label: data.baselineLabel,
          stroke: ghostStroke,
          width: 1.8,
          dash: [5, 4],
        },
      ],
      legend: { show: true },
    };

    const instance = new uPlot(opts, plotData, host);
    uplotRef.current = instance;

    const ro = new ResizeObserver(() => {
      if (host.clientWidth > 0) {
        instance.setSize({ width: host.clientWidth, height: 220 });
      }
    });
    ro.observe(host);

    return () => {
      ro.disconnect();
      instance.destroy();
      uplotRef.current = null;
    };
  }, [data, useLog]);

  return (
    <div className="aero-panel p-5 md:p-6 space-y-5">
      <div className="flex flex-wrap items-center justify-between gap-3 border-b border-[var(--border)] pb-4">
        <div className="flex flex-wrap gap-1.5" role="tablist" aria-label="Benchmark scenarios">
          {(
            [
              ['shm-ipc', 'SHM Zero-Copy IPC'],
              ['hil-calm', 'Core-2 HIL CALM'],
              ['hil-churn', 'Core-2 HIL CHURN'],
              ['petal-16k', '16 KB PetalSwap'],
            ] as Array<[ScenarioId, string]>
          ).map(([id, label]) => (
            <button
              key={id}
              type="button"
              role="tab"
              aria-selected={scenario === id}
              className={`aero-btn font-mono-tech text-xs !min-h-[32px] !px-3 ${scenario === id ? 'aero-btn-active' : ''}`}
              onClick={() => setScenario(id)}
            >
              {label}
            </button>
          ))}
        </div>

        <button
          type="button"
          className="aero-btn font-mono-tech text-xs !min-h-[32px] !px-3"
          onClick={() => setUseLog((v) => !v)}
          aria-pressed={useLog}
        >
          Scale: {useLog ? 'log10' : 'linear'}
        </button>
      </div>

      <div>
        <h3 className="text-base font-semibold text-[var(--ink)] m-0">{data.title}</h3>
        <p className="text-xs font-mono-tech text-[var(--ink-muted)] mt-1 m-0">{data.subtitle}</p>
      </div>

      {/* Bullet / horizontal log10 comparison bars */}
      <div className="space-y-3" aria-label={`${data.title} latency bars`}>
        {data.bars.map((row) => (
          <div key={row.label} className="grid grid-cols-1 md:grid-cols-[210px_1fr_185px] items-center gap-2.5">
            <div>
              <div className="text-sm font-medium text-[var(--ink)]">{row.label}</div>
              <div className="text-[11px] font-mono-tech text-[var(--ink-muted)]">{row.sub}</div>
            </div>
            <div className="relative h-5 bg-[var(--bg-canvas)] border border-[var(--border)] rounded-[3px] overflow-hidden">
              <div
                className="h-full transition-[width] duration-300"
                style={{
                  width: widthPct(row.p50Ns),
                  background: row.isOctulip ? 'var(--signal-ok)' : 'var(--signal-serious)',
                }}
              />
            </div>
            <div className="text-xs font-mono-tech text-[var(--ink-soft)] md:text-right">
              <strong className="text-[var(--ink)]">{fmtNs(row.p50Ns)}</strong>
              {row.ratio ? <span className="text-[var(--ink-muted)]"> · {row.ratio}</span> : null}
            </div>
          </div>
        ))}
      </div>

      {/* uPlot 2D Canvas Percentile Envelope */}
      <div className="pt-3 border-t border-[var(--border)]">
        <div className="text-[11px] font-mono-tech text-[var(--ink-muted)] mb-2">{data.waveTitle}</div>
        <div ref={chartHostRef} className="w-full min-h-[220px]" />
      </div>

      {/* Accessible Data Table */}
      <div className="overflow-x-auto pt-2">
        <table className="w-full text-left border-collapse text-xs font-mono-tech">
          <thead>
            <tr className="border-b border-[var(--border)] text-[var(--ink-muted)]">
              <th className="py-2 pr-4">Stack</th>
              <th className="py-2 pr-4">p50</th>
              <th className="py-2 pr-4">p99</th>
              <th className="py-2 pr-4">p99.9</th>
              <th className="py-2">Allocs</th>
            </tr>
          </thead>
          <tbody>
            {data.bars.map((row) => (
              <tr key={row.label} className="border-b border-[var(--border)] last:border-b-0 text-[var(--ink-soft)]">
                <td className="py-2 pr-4 text-[var(--ink)] font-medium">{row.label}</td>
                <td className="py-2 pr-4">{fmtNs(row.p50Ns)}</td>
                <td className="py-2 pr-4">{row.p99Ns ? fmtNs(row.p99Ns) : '—'}</td>
                <td className="py-2 pr-4">{row.p999Ns ? fmtNs(row.p999Ns) : '—'}</td>
                <td className="py-2">{row.allocs ?? '—'}</td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>

      <div className="text-[11px] font-mono-tech text-[var(--ink-muted)]">Source: {data.source}</div>
    </div>
  );
}
