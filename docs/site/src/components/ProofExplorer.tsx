import React, { useMemo, useState } from 'react';
import manifest from '../data/proofs.json';

interface ProofEntry {
  id: string;
  engine: string;
  name: string;
  path: string;
  scope: string;
  status: string;
  count: number;
  metric: string;
  sample: string[];
  summary: string;
}

const ENGINES = ['All', 'Lean 4', 'TLA+/TLC2', 'GenMC RC11', 'Clang 20 RTSan'] as const;

export default function ProofExplorer() {
  const [engine, setEngine] = useState<(typeof ENGINES)[number]>('All');
  const [scope, setScope] = useState<'All' | 'Open-Core' | 'Private / Commercial'>('All');
  const [query, setQuery] = useState('');
  const [selected, setSelected] = useState<ProofEntry | null>((manifest.entries as ProofEntry[])[0] ?? null);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return (manifest.entries as ProofEntry[]).filter((e) => {
      if (engine !== 'All' && e.engine !== engine) return false;
      if (scope !== 'All' && e.scope !== scope) return false;
      if (q && !`${e.name} ${e.path} ${e.summary} ${e.sample.join(' ')}`.toLowerCase().includes(q)) {
        return false;
      }
      return true;
    });
  }, [engine, scope, query]);

  const badgeStyle = (status: string) => {
    if (status === 'NEG_CTRL') {
      return { color: 'var(--signal-warn)', borderColor: 'var(--signal-warn)', background: 'var(--signal-warn-soft)' };
    }
    if (status === 'WARN') {
      return { color: 'var(--signal-crit)', borderColor: 'var(--signal-crit)', background: 'var(--signal-crit-soft)' };
    }
    return { color: 'var(--signal-ok)', borderColor: 'var(--signal-ok)', background: 'var(--signal-ok-soft)' };
  };

  return (
    <div className="aero-panel p-5 md:p-6 space-y-5">
      <div className="flex flex-wrap items-center justify-between gap-3 border-b border-[var(--border)] pb-4">
        <div className="flex flex-wrap gap-1.5" role="group" aria-label="Filter by verification engine">
          {ENGINES.map((item) => (
            <button
              key={item}
              type="button"
              className={`aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5 ${engine === item ? 'aero-btn-active' : ''}`}
              onClick={() => setEngine(item)}
            >
              {item}
            </button>
          ))}
        </div>

        <div className="flex flex-wrap items-center gap-2">
          <select
            id="proof-scope-filter"
            name="proof-scope"
            aria-label="Filter by scope"
            value={scope}
            onChange={(ev) => setScope(ev.target.value as typeof scope)}
            className="aero-btn font-mono-tech text-xs !min-h-[30px] !px-2"
          >
            <option value="All">All scopes</option>
            <option value="Open-Core">Open-Core (AGPL-3.0)</option>
            <option value="Private / Commercial">Private / Commercial</option>
          </select>
          <input
            id="proof-search-input"
            name="proof-search"
            type="search"
            value={query}
            onChange={(ev) => setQuery(ev.target.value)}
            placeholder="Filter proofs…"
            aria-label="Filter proof entries"
            className="aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5 text-left w-[170px]"
          />
        </div>
      </div>

      {/* Auto-generated manifest summary */}
      <div className="grid grid-cols-2 md:grid-cols-4 gap-3 font-mono-tech text-xs">
        <div className="p-3 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)]">
          <div className="text-[var(--ink-muted)]">Lean 4 Open-Core</div>
          <div className="text-lg font-semibold text-[var(--ink)] mt-0.5">
            {manifest.summary.leanOpenCoreTheorems} <span className="text-xs font-normal text-[var(--ink-muted)]">({manifest.summary.leanOpenCoreModules} files)</span>
          </div>
        </div>
        <div className="p-3 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)]">
          <div className="text-[var(--ink-muted)]">Lean 4 LicenseV2</div>
          <div className="text-lg font-semibold text-[var(--ink)] mt-0.5">
            {manifest.summary.leanPrivateTheorems} <span className="text-xs font-normal text-[var(--ink-muted)]">(private)</span>
          </div>
        </div>
        <div className="p-3 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)]">
          <div className="text-[var(--ink-muted)]">TLA+ / TLC2 Specs</div>
          <div className="text-lg font-semibold text-[var(--ink)] mt-0.5">{manifest.summary.tlaSpecsCount}</div>
        </div>
        <div className="p-3 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)]">
          <div className="text-[var(--ink-muted)]">Clang 20 RTSan</div>
          <div className="text-lg font-semibold text-[var(--signal-ok)] mt-0.5">
            {manifest.summary.rtsanPathsCount} paths
          </div>
        </div>
      </div>

      <div className="grid grid-cols-1 lg:grid-cols-[1fr_320px] gap-4">
        <div className="overflow-x-auto max-h-[360px] overflow-y-auto border border-[var(--border)] rounded-[4px]">
          <table className="w-full text-left border-collapse text-xs">
            <thead className="sticky top-0 bg-[var(--bg-surface)] border-b border-[var(--border)] font-mono-tech text-[var(--ink-muted)]">
              <tr>
                <th className="py-2 px-3">Module / Model</th>
                <th className="py-2 px-3">Engine</th>
                <th className="py-2 px-3">Evidence</th>
                <th className="py-2 px-3">Status</th>
              </tr>
            </thead>
            <tbody>
              {filtered.map((entry) => {
                const active = selected?.id === entry.id;
                return (
                  <tr
                    key={entry.id}
                    onClick={() => setSelected(entry)}
                    className="border-b border-[var(--border)] last:border-b-0 cursor-pointer transition-colors"
                    style={{ background: active ? 'var(--bg-elevated)' : 'transparent' }}
                  >
                    <td className="py-2 px-3 font-medium text-[var(--ink)]">{entry.name}</td>
                    <td className="py-2 px-3 font-mono-tech text-[var(--ink-muted)]">{entry.engine}</td>
                    <td className="py-2 px-3 font-mono-tech text-[var(--ink-soft)]">{entry.metric}</td>
                    <td className="py-2 px-3">
                      <span
                        className="inline-block px-1.5 py-0.5 text-[10px] font-mono-tech font-semibold rounded-[3px] border"
                        style={badgeStyle(entry.status)}
                      >
                        {entry.status === 'NEG_CTRL' ? 'NEG CTRL' : entry.status}
                      </span>
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>

        <aside className="p-4 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)] space-y-3">
          {selected ? (
            <>
              <div className="flex items-center justify-between gap-2">
                <span className="font-semibold text-sm text-[var(--ink)]">{selected.name}</span>
                <span className="font-mono-tech text-[10px] px-1.5 py-0.5 rounded-[3px] border" style={badgeStyle(selected.status)}>
                  {selected.status === 'NEG_CTRL' ? 'NEG CTRL' : selected.status}
                </span>
              </div>
              <div className="text-xs font-mono-tech text-[var(--ink-muted)] break-all">{selected.path}</div>
              <p className="text-xs text-[var(--ink-soft)] m-0 leading-relaxed">{selected.summary}</p>
              <div className="pt-2 border-t border-[var(--border)]">
                <div className="text-[11px] font-mono-tech text-[var(--ink-muted)] mb-1.5">Key symbols / checks</div>
                <div className="flex flex-wrap gap-1">
                  {selected.sample.map((sym) => (
                    <span
                      key={sym}
                      className="px-1.5 py-0.5 text-[11px] font-mono-tech rounded-[3px] bg-[var(--bg-panel)] border border-[var(--border)] text-[var(--ink-soft)]"
                    >
                      {sym}
                    </span>
                  ))}
                </div>
              </div>
              <div className="text-[11px] font-mono-tech text-[var(--ink-muted)]">Scope: {selected.scope}</div>
            </>
          ) : (
            <p className="text-xs text-[var(--ink-muted)] m-0">Select a verification entry to inspect details.</p>
          )}
        </aside>
      </div>
    </div>
  );
}
