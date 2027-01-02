import React, { useMemo, useState } from 'react';
import proofManifest from '../data/proofs.json';

interface ProofEntry {
  id: string;
  engine: string;
  name: string;
  path: string;
  scope: string;
  status: string;
  count: number;
  metric: string;
  sample?: string[];
  summary: string;
}

const ENGINES = ['All', 'Lean 4', 'TLA+', 'GenMC', 'RTSan'] as const;

export default function ProofExplorer() {
  const entries = (proofManifest.entries || []) as ProofEntry[];
  const [engine, setEngine] = useState<(typeof ENGINES)[number]>('All');
  const [query, setQuery] = useState('');
  const [view, setView] = useState<'constellation' | 'list'>('constellation');
  const [selectedId, setSelectedId] = useState<string>(entries[0]?.id ?? '');

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return entries.filter((item) => {
      const matchEngine =
        engine === 'All' ||
        (engine === 'TLA+' ? item.engine.includes('TLA') : item.engine === engine);
      const matchQuery =
        !q ||
        item.name.toLowerCase().includes(q) ||
        item.path.toLowerCase().includes(q) ||
        item.summary.toLowerCase().includes(q);
      return matchEngine && matchQuery;
    });
  }, [entries, engine, query]);

  const selected = useMemo(
    () =>
      filtered.find((e) => e.id === selectedId) ??
      entries.find((e) => e.id === selectedId) ??
      filtered[0] ??
      entries[0],
    [filtered, entries, selectedId],
  );

  // Assign each entry to one of 4 concentric constellation orbits
  const nodes = useMemo(() => {
    const ringBuckets: Record<number, ProofEntry[]> = { 1: [], 2: [], 3: [], 4: [] };
    filtered.forEach((e) => {
      if (e.engine === 'Lean 4' && e.scope === 'Open-Core') ringBuckets[1].push(e);
      else if (e.engine.includes('TLA')) ringBuckets[2].push(e);
      else if (e.engine === 'GenMC' || e.engine === 'RTSan') ringBuckets[3].push(e);
      else ringBuckets[4].push(e);
    });

    const radii: Record<number, number> = { 1: 72, 2: 122, 3: 170, 4: 214 };
    const cx = 250;
    const cy = 240;
    const out: Array<{ entry: ProofEntry; ring: number; x: number; y: number }> = [];

    [1, 2, 3, 4].forEach((ring) => {
      const list = ringBuckets[ring];
      const r = radii[ring];
      list.forEach((entry, i) => {
        const angle = -Math.PI / 2 + (i / Math.max(list.length, 1)) * Math.PI * 2 + ring * 0.25;
        out.push({
          entry,
          ring,
          x: cx + Math.cos(angle) * r,
          y: cy + Math.sin(angle) * r,
        });
      });
    });
    return out;
  }, [filtered]);

  const renderShape = (ring: number, isSelected: boolean) => {
    const fill = isSelected
      ? 'var(--accent-solid)'
      : ring === 1
        ? 'var(--accent)'
        : ring === 2
          ? 'var(--signal-ok)'
          : ring === 3
            ? 'var(--signal-warn)'
            : 'var(--ink-secondary)';
    const stroke = isSelected ? 'var(--ink)' : 'var(--surface)';

    if (ring === 1) return <circle r={isSelected ? 10 : 7.5} fill={fill} stroke={stroke} strokeWidth="2" />;
    if (ring === 2) return <polygon points="0,-9 9,0 0,9 -9,0" fill={fill} stroke={stroke} strokeWidth="2" />;
    if (ring === 3) return <polygon points="0,-9 8.5,6.5 -8.5,6.5" fill={fill} stroke={stroke} strokeWidth="2" />;
    return <rect x="-7.5" y="-7.5" width="15" height="15" rx="1" fill={fill} stroke={stroke} strokeWidth="2" />;
  };

  return (
    <div className="specimen-panel p-5 md:p-8" data-surface="paper">
      {/* Filter & Search Toolbar */}
      <div className="flex flex-col lg:flex-row lg:items-end justify-between gap-4 pb-6 border-b border-[var(--border)]">
        <div className="flex flex-wrap gap-2" role="group" aria-label="Filter verification engines">
          {ENGINES.map((eng) => (
            <button
              key={eng}
              type="button"
              className="btn-chip"
              aria-pressed={engine === eng}
              onClick={() => setEngine(eng)}
            >
              {eng}
            </button>
          ))}
        </div>

        <div className="flex flex-wrap items-end gap-3">
          <div className="flex flex-col gap-1 min-w-[200px]">
            <label htmlFor="proof-search" className="font-mono-tech text-xs text-[var(--ink-secondary)]">
              Search modules
            </label>
            <input
              id="proof-search"
              type="search"
              value={query}
              onChange={(e) => setQuery(e.target.value)}
              placeholder="e.g. ChaseLev, Spsc"
              className="min-h-[44px] md:min-h-[36px] px-3 bg-[var(--surface)] border border-[var(--border-ui)] rounded-[2px] font-mono-tech text-xs text-[var(--ink)]"
            />
          </div>

          <div className="flex gap-1" role="group" aria-label="Proof explorer view">
            <button
              type="button"
              className="btn-chip"
              aria-pressed={view === 'constellation'}
              onClick={() => setView('constellation')}
            >
              Constellation
            </button>
            <button
              type="button"
              className="btn-chip"
              aria-pressed={view === 'list'}
              onClick={() => setView('list')}
            >
              Dossier List
            </button>
          </div>
        </div>
      </div>

      {/* Main Split: 4-Ring SVG Constellation / Hairline List + Sticky Specimen Dossier */}
      <div className="mt-6 grid grid-cols-1 lg:grid-cols-12 gap-8 items-start">
        <div className="lg:col-span-7">
          {view === 'constellation' ? (
            <div>
              <div className="flex flex-wrap items-center gap-x-5 gap-y-2 mb-3 font-mono-tech text-xs text-[var(--ink-secondary)]">
                <span className="inline-flex items-center gap-1.5">
                  <svg width="12" height="12" aria-hidden="true"><circle cx="6" cy="6" r="5" fill="var(--accent)" /></svg>
                  Lean 4 Open-Core ({proofManifest.summary.leanOpenCoreTheorems})
                </span>
                <span className="inline-flex items-center gap-1.5">
                  <svg width="12" height="12" aria-hidden="true"><polygon points="6,1 11,6 6,11 1,6" fill="var(--signal-ok)" /></svg>
                  TLA+ ({proofManifest.summary.tlaSpecsCount})
                </span>
                <span className="inline-flex items-center gap-1.5">
                  <svg width="12" height="12" aria-hidden="true"><polygon points="6,1 11,10 1,10" fill="var(--signal-warn)" /></svg>
                  GenMC / RTSan ({proofManifest.summary.genmcDriversCount}+{proofManifest.summary.rtsanPathsCount})
                </span>
                <span className="inline-flex items-center gap-1.5">
                  <svg width="12" height="12" aria-hidden="true"><rect x="1.5" y="1.5" width="9" height="9" fill="var(--ink-secondary)" /></svg>
                  LicenseV2 ({proofManifest.summary.leanPrivateTheorems})
                </span>
              </div>

              <svg
                viewBox="0 0 500 480"
                className="w-full max-w-[520px] mx-auto block"
                role="group"
                aria-label="Interactive formal verification constellation across 4 concentric orbits"
              >
                {/* Concentric Orbits */}
                <circle cx="250" cy="240" r="72" fill="none" stroke="var(--border)" strokeWidth="1" />
                <circle cx="250" cy="240" r="122" fill="none" stroke="var(--border)" strokeWidth="1" />
                <circle cx="250" cy="240" r="170" fill="none" stroke="var(--border)" strokeWidth="1" />
                <circle cx="250" cy="240" r="214" fill="none" stroke="var(--border-ui)" strokeWidth="1" strokeDasharray="4 5" />

                {/* Center anchor */}
                <circle cx="250" cy="240" r="26" fill="var(--surface-subtle)" stroke="var(--accent)" strokeWidth="1.5" />
                <text x="250" y="238" textAnchor="middle" fill="var(--ink)" fontSize="11" fontWeight="600" fontFamily="var(--font-mono)">
                  0 sorry
                </text>
                <text x="250" y="252" textAnchor="middle" fill="var(--ink-muted)" fontSize="10" fontFamily="var(--font-mono)">
                  {proofManifest.summary.leanTotalTheorems} thms
                </text>

                {/* Interactive Nodes */}
                {nodes.map(({ entry, ring, x, y }) => {
                  const isSel = selected?.id === entry.id;
                  return (
                    <g
                      key={entry.id}
                      transform={`translate(${x}, ${y})`}
                      role="button"
                      tabIndex={0}
                      aria-label={`${entry.engine} ${entry.name}: ${entry.metric}`}
                      aria-pressed={isSel}
                      className="cursor-pointer focus:outline-none"
                      onClick={() => setSelectedId(entry.id)}
                      onKeyDown={(e) => {
                        if (e.key === 'Enter' || e.key === ' ') {
                          e.preventDefault();
                          setSelectedId(entry.id);
                        }
                      }}
                    >
                      <circle r="18" fill="transparent" />
                      {renderShape(ring, isSel)}
                      {isSel && (
                        <circle r="14" fill="none" stroke="var(--accent)" strokeWidth="1.5" />
                      )}
                    </g>
                  );
                })}
              </svg>
            </div>
          ) : (
            <ul className="m-0 p-0 list-none divide-y divide-[var(--border)] border-t border-b border-[var(--border)] max-h-[480px] overflow-y-auto">
              {filtered.map((item) => {
                const isSel = selected?.id === item.id;
                return (
                  <li key={item.id}>
                    <button
                      type="button"
                      onClick={() => setSelectedId(item.id)}
                      aria-pressed={isSel}
                      className="w-full min-h-[44px] px-3 py-3 text-left flex items-center justify-between gap-4 cursor-pointer transition-colors"
                      style={{
                        backgroundColor: isSel ? 'var(--accent-tint)' : 'transparent',
                      }}
                    >
                      <div className="min-w-0">
                        <div className="font-mono-tech text-xs font-semibold text-[var(--ink)] truncate">
                          {item.name}
                        </div>
                        <div className="font-mono-tech text-xs text-[var(--ink-muted)] truncate">
                          {item.engine} · {item.scope}
                        </div>
                      </div>
                      <span className="font-mono-tech text-xs text-[var(--accent)] shrink-0 tabular-nums">
                        {item.metric}
                      </span>
                    </button>
                  </li>
                );
              })}
              {filtered.length === 0 && (
                <li className="py-8 text-center font-mono-tech text-xs text-[var(--ink-muted)]">
                  No verification modules match “{query}”.
                </li>
              )}
            </ul>
          )}
        </div>

        {/* Sticky Oxide-RFD Specimen Dossier Card */}
        <div className="lg:col-span-5 lg:sticky lg:top-20 border border-[var(--border)] bg-[var(--surface-subtle)] p-5 rounded-[2px]">
          {selected ? (
            <>
              <div className="flex flex-wrap items-center justify-between gap-2 pb-3 border-b border-[var(--border)]">
                <span className="font-mono-tech text-xs font-semibold text-[var(--accent)] uppercase tracking-wider">
                  {selected.engine}
                </span>
                <span
                  className="px-2 py-0.5 font-mono-tech text-xs rounded-[2px] border"
                  style={{
                    borderColor: selected.scope === 'Open-Core' ? 'var(--signal-ok)' : 'var(--border-ui)',
                    color: selected.scope === 'Open-Core' ? 'var(--signal-ok)' : 'var(--ink-secondary)',
                    backgroundColor: 'var(--surface)',
                  }}
                >
                  {selected.scope}
                </span>
              </div>

              <h3 className="mt-4 text-lg font-semibold text-[var(--ink)]">{selected.name}</h3>
              <p className="mt-1 font-mono-tech text-xs text-[var(--ink-muted)] break-all">
                {selected.path}
              </p>

              <p className="mt-4 text-sm text-[var(--ink-secondary)] leading-relaxed m-0">
                {selected.summary}
              </p>

              <div className="mt-4 pt-3 border-t border-[var(--border)] flex items-center justify-between font-mono-tech text-xs">
                <span className="text-[var(--ink-muted)]">Coverage / Count</span>
                <strong className="text-[var(--ink)] tabular-nums">{selected.metric}</strong>
              </div>

              {selected.sample && selected.sample.length > 0 && (
                <div className="mt-4 pt-3 border-t border-[var(--border)]">
                  <div className="font-mono-tech text-xs text-[var(--ink-muted)] mb-2">
                    Verified theorems / invariants
                  </div>
                  <ul className="m-0 p-0 list-none space-y-1.5">
                    {selected.sample.map((sym) => (
                      <li
                        key={sym}
                        className="font-mono-tech text-xs px-2.5 py-1.5 bg-[var(--surface)] border border-[var(--border)] rounded-[2px] text-[var(--ink)] break-all"
                      >
                        {sym}
                      </li>
                    ))}
                  </ul>
                </div>
              )}

              <div className="mt-4 pt-3 border-t border-[var(--border)] font-mono-tech text-xs text-[var(--ink-muted)]">
                Status: <strong className="text-[var(--signal-ok)]">{selected.status}</strong> · RTSan CI Run #{proofManifest.summary.rtsanRunId}
              </div>
            </>
          ) : (
            <p className="font-mono-tech text-xs text-[var(--ink-muted)] m-0">
              Select a constellation node to inspect its verified proof dossier.
            </p>
          )}
        </div>
      </div>
    </div>
  );
}
