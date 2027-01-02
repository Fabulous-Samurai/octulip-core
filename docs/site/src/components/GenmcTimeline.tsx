import React, { useState } from 'react';
import { ChevronLeft, ChevronRight } from 'lucide-react';

type Variant = 'buggy' | 'fixed';

interface StepSpec {
  step: number;
  label: string;
  actor: string;
  buggyDetail: string;
  fixedDetail: string;
}

const STEPS: StepSpec[] = [
  {
    step: 0,
    label: 'push() stores payload',
    actor: 'Owner',
    buggyDetail: 'Writes kItem1 into buffer_[0] before advancing bottom_.',
    fixedDetail: 'Writes kItem1 into buffer_[0] before advancing bottom_.',
  },
  {
    step: 1,
    label: 'push() publishes bottom_',
    actor: 'Owner',
    buggyDetail: 'bottom_.store(b + 1, memory_order_release) creates release head.',
    fixedDetail: 'bottom_.store(b + 1, memory_order_release) creates release head.',
  },
  {
    step: 2,
    label: 'pop() decrements bottom_',
    actor: 'Owner',
    buggyDetail: 'bottom_.store(b, memory_order_relaxed) BREAKS the P0982R1 release sequence.',
    fixedDetail: 'bottom_.store(b, memory_order_release) PRESERVES happens-before publication.',
  },
  {
    step: 3,
    label: 'steal() loads bottom_',
    actor: 'Thief',
    buggyDetail: 'bottom_.load(memory_order_acquire) does NOT synchronize-with push() write.',
    fixedDetail: 'bottom_.load(memory_order_acquire) synchronizes-with pop() & push() writes.',
  },
  {
    step: 4,
    label: 'steal() reads & CAS(top_)',
    actor: 'Thief',
    buggyDetail: 'Thief reads uninitialized 0 from buffer_[0] and wins CAS(top_) → ASSERTION FAIL.',
    fixedDetail: 'Thief is guaranteed to observe kItem1 → VERIFIED (0 errors in GenMC RC11).',
  },
];

export default function GenmcTimeline() {
  const [variant, setVariant] = useState<Variant>('buggy');
  const [step, setStep] = useState<number>(4);

  const isBuggy = variant === 'buggy';
  const current = STEPS[step];

  const selectVariant = (next: Variant) => {
    setVariant(next);
    window.dispatchEvent(
      new CustomEvent('octulip:stage-signal', {
        detail: next === 'buggy' ? 'rc11-broken' : 'rc11-fixed',
      }),
    );
  };

  // X positions for 5 discrete steps across the 3-lane schematic
  const xs = [130, 265, 400, 535, 670];

  return (
    <div className="specimen-panel p-5 md:p-8" data-surface="paper">
      {/* Header + Buggy / Fixed Toggle */}
      <div className="flex flex-wrap items-center justify-between gap-4 pb-6 border-b border-[var(--border)]">
        <div>
          <span className="section-eyebrow">GenMC v0.20.0 · RC11 Model Checking</span>
          <h3 className="mt-1 text-xl font-semibold text-[var(--ink)]">
            ChaseLevDeque::pop() Release-Sequence Causality Board
          </h3>
        </div>

        <div className="flex flex-wrap gap-2" role="group" aria-label="Memory ordering variant">
          <button
            type="button"
            className="btn-chip"
            aria-pressed={isBuggy}
            onClick={() => selectVariant('buggy')}
          >
            ✕ Buggy · relaxed
          </button>
          <button
            type="button"
            className="btn-chip"
            aria-pressed={!isBuggy}
            onClick={() => selectVariant('fixed')}
          >
            ✓ Fixed · release
          </button>
        </div>
      </div>

      {/* Verdict Banner (Color + Shape + Evidence) */}
      <div
        className="mt-5 p-4 border rounded-[2px] flex flex-wrap items-center justify-between gap-3"
        style={{
          backgroundColor: isBuggy ? 'var(--signal-crit-bg)' : 'var(--signal-ok-bg)',
          borderColor: isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)',
          color: isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)',
        }}
        role="status"
        aria-live="polite"
      >
        <div className="font-mono-tech text-xs md:text-sm font-semibold">
          {isBuggy
            ? '✕ ASSERTION VIOLATION: v == 0 (expected kItem1 || kItem2)'
            : '✓ VERIFIED: happens-before intact — Thief observes kItem1'}
        </div>
        <div className="font-mono-tech text-xs">
          {isBuggy ? '10 executions · 0.15 s · P0982R1' : '0 errors · core/chase_lev_deque.h'}
        </div>
      </div>

      {/* Bartosz-style 3-Lane SVG Happens-Before Schematic */}
      <div className="mt-6 overflow-x-auto -mx-2 px-2">
        <svg
          viewBox="0 0 760 280"
          className="w-full min-w-[640px] block"
          role="img"
          aria-label={`Three-lane RC11 causality diagram in ${isBuggy ? 'buggy relaxed' : 'fixed release'} mode at step ${step + 1} of 5`}
        >
          <defs>
            <marker id="hb-ok" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto">
              <path d="M0,1 L7,4 L0,7 Z" fill="var(--accent-solid)" />
            </marker>
            <marker id="hb-bad" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto">
              <path d="M0,1 L7,4 L0,7 Z" fill="var(--signal-crit)" />
            </marker>
          </defs>

          {/* Horizontal swimlanes */}
          {[
            { y: 56, label: 'Owner Thread', sub: 'push() / pop()' },
            { y: 140, label: 'Shared Slot', sub: 'buffer_[0]' },
            { y: 224, label: 'Thief Thread', sub: 'steal()' },
          ].map((lane) => (
            <g key={lane.label}>
              <line x1="110" y1={lane.y} x2="730" y2={lane.y} stroke="var(--border-ui)" strokeWidth="1.5" />
              <text x="0" y={lane.y - 2} fill="var(--ink)" fontSize="13" fontWeight="600" fontFamily="var(--font-sans)">
                {lane.label}
              </text>
              <text x="0" y={lane.y + 15} fill="var(--ink-muted)" fontSize="11" fontFamily="var(--font-mono)">
                {lane.sub}
              </text>
            </g>
          ))}

          {/* Step 0: Owner writes kItem1 to buffer_[0] */}
          {step >= 0 && (
            <g>
              <path
                d={`M ${xs[0]} 56 L ${xs[0]} 126`}
                stroke="var(--ink-secondary)"
                strokeWidth="2"
                fill="none"
                markerEnd="url(#hb-ok)"
              />
              <circle cx={xs[0]} cy={56} r="7" fill="var(--ink)" />
              <rect x={xs[0] - 32} y={126} width="64" height="28" rx="2" fill="var(--surface)" stroke="var(--ink)" strokeWidth="1.5" />
              <text x={xs[0]} y={144} textAnchor="middle" fill="var(--ink)" fontSize="11" fontFamily="var(--font-mono)">
                kItem1
              </text>
              <text x={xs[0]} y={34} textAnchor="middle" fill="var(--ink-secondary)" fontSize="11" fontFamily="var(--font-mono)">
                write buf
              </text>
            </g>
          )}

          {/* Step 1: push() store release */}
          {step >= 1 && (
            <g>
              <line x1={xs[0] + 8} y1={56} x2={xs[1] - 8} y2={56} stroke="var(--ink)" strokeWidth="2" />
              <circle cx={xs[1]} cy={56} r="7" fill="var(--accent-solid)" />
              <text x={xs[1]} y={34} textAnchor="middle" fill="var(--accent)" fontSize="11" fontWeight="600" fontFamily="var(--font-mono)">
                store(rel)
              </text>
              <text x={xs[1]} y={82} textAnchor="middle" fill="var(--ink-muted)" fontSize="11" fontFamily="var(--font-mono)">
                b+1
              </text>
            </g>
          )}

          {/* Step 2: pop() store relaxed vs release */}
          {step >= 2 && (
            <g>
              <line x1={xs[1] + 8} y1={56} x2={xs[2] - 8} y2={56} stroke={isBuggy ? 'var(--signal-crit)' : 'var(--accent-solid)'} strokeWidth="2" strokeDasharray={isBuggy ? '5 4' : undefined} />
              {isBuggy ? (
                <polygon
                  points={`${xs[2]},47 ${xs[2] + 9},56 ${xs[2]},65 ${xs[2] - 9},56`}
                  fill="var(--signal-crit)"
                />
              ) : (
                <circle cx={xs[2]} cy={56} r="7" fill="var(--accent-solid)" />
              )}
              <text
                x={xs[2]}
                y={34}
                textAnchor="middle"
                fill={isBuggy ? 'var(--signal-crit)' : 'var(--accent)'}
                fontSize="11"
                fontWeight="700"
                fontFamily="var(--font-mono)"
              >
                {isBuggy ? 'store(rlx)' : 'store(rel)'}
              </text>
              <text x={xs[2] - 10} y={84} textAnchor="end" fill="var(--ink-muted)" fontSize="11" fontFamily="var(--font-mono)">
                {isBuggy ? 'seq broken' : 'seq intact'}
              </text>
            </g>
          )}

          {/* Step 3: Synchronizes-with arc to steal() load(acquire) */}
          {step >= 3 && (
            <g>
              {isBuggy ? (
                <>
                  <path
                    d={`M ${xs[2]} 65 Q ${(xs[2] + xs[3]) / 2} 120 ${xs[3]} 214`}
                    stroke="var(--signal-crit)"
                    strokeWidth="2.5"
                    strokeDasharray="6 5"
                    fill="none"
                  />
                  {/* Snapped X icon in the middle */}
                  <rect x={(xs[2] + xs[3]) / 2 - 44} y="126" width="88" height="28" rx="2" fill="var(--signal-crit-bg)" stroke="var(--signal-crit)" strokeWidth="1.5" />
                  <text x={(xs[2] + xs[3]) / 2} y="144" textAnchor="middle" fill="var(--signal-crit)" fontSize="11" fontWeight="700" fontFamily="var(--font-mono)">
                    ✕ NO sw:
                  </text>
                </>
              ) : (
                <>
                  <path
                    d={`M ${xs[2]} 65 Q ${(xs[2] + xs[3]) / 2} 120 ${xs[3]} 212`}
                    stroke="var(--accent-solid)"
                    strokeWidth="3"
                    fill="none"
                    markerEnd="url(#hb-ok)"
                  />
                  <rect x={(xs[2] + xs[3]) / 2 - 44} y="126" width="88" height="28" rx="2" fill="var(--accent-tint)" stroke="var(--accent-solid)" strokeWidth="1.5" />
                  <text x={(xs[2] + xs[3]) / 2} y="144" textAnchor="middle" fill="var(--accent)" fontSize="11" fontWeight="700" fontFamily="var(--font-mono)">
                    sw: intact
                  </text>
                </>
              )}
              <circle cx={xs[3]} cy={224} r="7" fill={isBuggy ? 'var(--signal-crit)' : 'var(--accent-solid)'} />
              <text x={xs[3]} y={252} textAnchor="middle" fill="var(--ink)" fontSize="11" fontFamily="var(--font-mono)">
                load(acq)
              </text>
            </g>
          )}

          {/* Step 4: Thief reads slot & CAS(top_) */}
          {step >= 4 && (
            <g>
              <line x1={xs[3] + 8} y1={224} x2={xs[4] - 8} y2={224} stroke="var(--ink)" strokeWidth="2" />
              <path
                d={`M ${xs[4]} 154 L ${xs[4]} 210`}
                stroke={isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)'}
                strokeWidth="2.5"
                fill="none"
                markerEnd={isBuggy ? 'url(#hb-bad)' : 'url(#hb-ok)'}
              />
              <rect
                x={xs[4] - 42}
                y={126}
                width="84"
                height="28"
                rx="2"
                fill={isBuggy ? 'var(--signal-crit-bg)' : 'var(--signal-ok-bg)'}
                stroke={isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)'}
                strokeWidth="1.5"
              />
              <text
                x={xs[4]}
                y={144}
                textAnchor="middle"
                fill={isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)'}
                fontSize="12"
                fontWeight="700"
                fontFamily="var(--font-mono)"
              >
                {isBuggy ? 'v = 0 ✕' : 'kItem1 ✓'}
              </text>
              <circle cx={xs[4]} cy={224} r="7" fill={isBuggy ? 'var(--signal-crit)' : 'var(--signal-ok)'} />
              <text x={xs[4]} y={252} textAnchor="middle" fill="var(--ink)" fontSize="11" fontFamily="var(--font-mono)">
                CAS(top_)
              </text>
            </g>
          )}
        </svg>
      </div>

      {/* Reactive Step Scrubber */}
      <div className="mt-5 pt-4 border-t border-[var(--border)] flex flex-col gap-3">
        <div className="flex flex-wrap items-center justify-between gap-2">
          <label htmlFor="rc11-step-slider" className="font-mono-tech text-xs font-medium text-[var(--ink)]">
            Step {step + 1} / {STEPS.length}: <span className="text-[var(--accent)]">{current.label}</span>
          </label>
          <div className="flex items-center gap-2">
            <button
              type="button"
              className="btn-secondary !px-3"
              onClick={() => setStep((s) => Math.max(0, s - 1))}
              disabled={step === 0}
              aria-label="Previous execution step"
            >
              <ChevronLeft size={14} aria-hidden="true" />
              <span>Prev</span>
            </button>
            <button
              type="button"
              className="btn-secondary !px-3"
              onClick={() => setStep((s) => Math.min(STEPS.length - 1, s + 1))}
              disabled={step === STEPS.length - 1}
              aria-label="Next execution step"
            >
              <span>Next</span>
              <ChevronRight size={14} aria-hidden="true" />
            </button>
          </div>
        </div>
        <input
          id="rc11-step-slider"
          type="range"
          min={0}
          max={4}
          step={1}
          value={step}
          onChange={(e) => setStep(Number(e.target.value))}
          className="swiss-range"
        />
        <p className="text-sm text-[var(--ink-secondary)] max-w-[68ch] m-0">
          <strong className="text-[var(--ink)]">{current.actor}:</strong>{' '}
          {isBuggy ? current.buggyDetail : current.fixedDetail}
        </p>
      </div>

      {/* Paired C++26 Single-Line Diff */}
      <div className="mt-6 border border-[var(--border)] rounded-[2px] overflow-hidden">
        <div className="px-4 py-2 bg-[var(--surface-subtle)] border-b border-[var(--border)] font-mono-tech text-xs text-[var(--ink-secondary)]">
          core/chase_lev_deque.h · pop() release-sequence fix (P0982R1)
        </div>
        <pre className="m-0 p-4 overflow-x-auto bg-[var(--surface)] font-mono-tech text-xs leading-relaxed">
          <div className="text-[var(--ink-muted)]">{`  int64_t b = bottom_.load(std::memory_order_relaxed) - 1;`}</div>
          <div
            className="px-2 py-0.5 rounded-[2px]"
            style={{
              backgroundColor: isBuggy ? 'var(--signal-crit-bg)' : 'transparent',
              color: isBuggy ? 'var(--signal-crit)' : 'var(--ink-muted)',
              fontWeight: isBuggy ? 600 : 400,
            }}
          >
            {`- bottom_.store(b, std::memory_order_relaxed); // breaks RC11 release sequence`}
          </div>
          <div
            className="px-2 py-0.5 rounded-[2px]"
            style={{
              backgroundColor: !isBuggy ? 'var(--signal-ok-bg)' : 'transparent',
              color: !isBuggy ? 'var(--signal-ok)' : 'var(--ink-muted)',
              fontWeight: !isBuggy ? 600 : 400,
            }}
          >
            {`+ bottom_.store(b, std::memory_order_release); // preserves happens-before`}
          </div>
        </pre>
      </div>
    </div>
  );
}
