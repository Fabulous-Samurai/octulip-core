import React, { useState } from 'react';

interface TimelineStep {
  num: number;
  title: string;
  actor: 'Owner Thread' | 'Thief Thread' | 'buffer_[0] / bottom_';
  buggyNote: string;
  fixedNote: string;
  buggyState: string;
  fixedState: string;
  isError?: boolean;
}

const STEPS: TimelineStep[] = [
  {
    num: 1,
    title: 'push(kItem1) publishes item',
    actor: 'Owner Thread',
    buggyNote: 'Writes kItem1 into buffer_[0], then executes bottom_.store(b + 1, memory_order_release).',
    fixedNote: 'Writes kItem1 into buffer_[0], then executes bottom_.store(b + 1, memory_order_release).',
    buggyState: 'buffer_[0] = kItem1 · bottom_ = 1 (release)',
    fixedState: 'buffer_[0] = kItem1 · bottom_ = 1 (release)',
  },
  {
    num: 2,
    title: 'pop() decrements bottom_',
    actor: 'Owner Thread',
    buggyNote: 'Uses bottom_.store(b, memory_order_relaxed). Under C++20/RC11 (P0982R1), a same-thread relaxed store BREAKS the release sequence!',
    fixedNote: 'Upgraded to bottom_.store(b, memory_order_release), keeping the release sequence intact for concurrent readers.',
    buggyState: 'RELEASE SEQUENCE BROKEN (relaxed)',
    fixedState: 'RELEASE SEQUENCE INTACT (release)',
    isError: true,
  },
  {
    num: 3,
    title: 'Concurrent steal() reads bottom_',
    actor: 'Thief Thread',
    buggyNote: 'bottom_.load(memory_order_acquire) no longer synchronizes-with push()\'s write to buffer_[0].',
    fixedNote: 'bottom_.load(memory_order_acquire) synchronizes-with the release store before observing the index.',
    buggyState: 'No happens-before edge to buffer_[0]',
    fixedState: 'Synchronizes-with edge established',
    isError: true,
  },
  {
    num: 4,
    title: 'steal() reads slot & wins CAS(top_)',
    actor: 'buffer_[0] / bottom_',
    buggyNote: 'Reads uninitialized/zero value (0) from buffer_[0] while winning CAS(top_).',
    fixedNote: 'Guaranteed to observe kItem1 or kItem2; stale zero read is mathematically impossible under RC11.',
    buggyState: 'OBSERVED v = 0 (INVALID!)',
    fixedState: 'OBSERVED v ∈ {kItem1, kItem2}',
    isError: true,
  },
  {
    num: 5,
    title: 'GenMC v0.20.0 catches defect',
    actor: 'Thief Thread',
    buggyNote: 'CI run #52590194649: Assertion violation (v == kItem1 || v == kItem2) found in 10 executions / 0.15 s.',
    fixedNote: 'Re-running GenMC v0.20.0 RC11 exhaustively explores executions with 0 violations.',
    buggyState: 'FAIL · 10 execs · 0.15 s',
    fixedState: 'PASS · 0 RC11 violations',
    isError: true,
  },
  {
    num: 6,
    title: 'Full RC11 driver suite verified',
    actor: 'Owner Thread',
    buggyNote: 'Cannot ship — fails formal model check even when conventional unit tests appear green.',
    fixedNote: '5/5 GenMC drivers PASS (SpscTulipSupervisor: 42,986 execs, SingleHopRing: 50 execs).',
    buggyState: 'BLOCKED',
    fixedState: '5/5 DRIVERS PASS',
  },
];

export default function GenmcTimeline() {
  const [stepIdx, setStepIdx] = useState(1);
  const [variant, setVariant] = useState<'buggy' | 'fixed'>('buggy');

  const active = STEPS[stepIdx];
  const isBug = variant === 'buggy';

  return (
    <div className="aero-panel p-5 md:p-6 space-y-5">
      <div className="flex flex-wrap items-center justify-between gap-3 border-b border-[var(--border)] pb-4">
        <div className="flex items-center gap-1.5" role="group" aria-label="Memory order variant">
          <button
            type="button"
            className={`aero-btn font-mono-tech text-xs !min-h-[32px] ${isBug ? 'aero-btn-crit' : ''}`}
            onClick={() => setVariant('buggy')}
          >
            Buggy (memory_order_relaxed)
          </button>
          <button
            type="button"
            className={`aero-btn font-mono-tech text-xs !min-h-[32px] ${!isBug ? 'aero-btn-active' : ''}`}
            onClick={() => setVariant('fixed')}
          >
            Fixed (memory_order_release)
          </button>
        </div>

        <div className="flex items-center gap-2">
          <button
            type="button"
            className="aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5"
            onClick={() => setStepIdx((i) => Math.max(0, i - 1))}
            disabled={stepIdx === 0}
          >
            Prev
          </button>
          <span className="font-mono-tech text-xs text-[var(--ink-muted)]">
            Step {stepIdx + 1} / {STEPS.length}
          </span>
          <button
            type="button"
            className="aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5"
            onClick={() => setStepIdx((i) => Math.min(STEPS.length - 1, i + 1))}
            disabled={stepIdx === STEPS.length - 1}
          >
            Next
          </button>
        </div>
      </div>

      {/* 3-lane interactive timeline */}
      <div className="grid grid-cols-1 md:grid-cols-6 gap-2" role="list" aria-label="GenMC execution steps">
        {STEPS.map((st, idx) => {
          const selected = idx === stepIdx;
          const bad = isBug && st.isError;
          return (
            <button
              key={st.num}
              type="button"
              role="listitem"
              onClick={() => setStepIdx(idx)}
              className="text-left p-2.5 rounded-[4px] border transition-colors cursor-pointer"
              style={{
                background: selected ? 'var(--bg-elevated)' : 'var(--bg-canvas)',
                borderColor: selected
                  ? bad
                    ? 'var(--signal-crit)'
                    : 'var(--signal-ok)'
                  : 'var(--border)',
              }}
            >
              <div className="font-mono-tech text-[11px] text-[var(--ink-muted)]">0{st.num} · {st.actor.split(' ')[0]}</div>
              <div className="text-xs font-medium text-[var(--ink)] mt-1 leading-snug">{st.title}</div>
            </button>
          );
        })}
      </div>

      {/* Active step detail + code diff */}
      <div className="grid grid-cols-1 lg:grid-cols-2 gap-4">
        <div className="p-4 rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)] space-y-2">
          <div className="flex items-center justify-between gap-2">
            <span className="font-mono-tech text-xs font-semibold text-[var(--ink)]">
              {active.actor}
            </span>
            <span
              className="font-mono-tech text-[11px] font-semibold px-2 py-0.5 rounded-[3px] border"
              style={{
                color: isBug && active.isError ? 'var(--signal-crit)' : 'var(--signal-ok)',
                borderColor: isBug && active.isError ? 'var(--signal-crit)' : 'var(--signal-ok)',
                background: isBug && active.isError ? 'var(--signal-crit-soft)' : 'var(--signal-ok-soft)',
              }}
            >
              {isBug ? active.buggyState : active.fixedState}
            </span>
          </div>
          <p className="text-sm text-[var(--ink-soft)] m-0">
            {isBug ? active.buggyNote : active.fixedNote}
          </p>
          <div className="text-[11px] font-mono-tech text-[var(--ink-muted)] pt-1">
            Ref: core/chase_lev_deque.h · verify/genmc_chase_lev.cpp · GenMC v0.20.0 (run #52590194649)
          </div>
        </div>

        <div className="rounded-[4px] bg-[var(--bg-canvas)] border border-[var(--border)] overflow-x-auto">
          <div className="px-3 py-1.5 border-b border-[var(--border)] font-mono-tech text-[11px] text-[var(--ink-muted)]">
            core/chase_lev_deque.h — ChaseLevDeque::pop()
          </div>
          <pre className="p-3 m-0 font-mono-tech text-xs leading-relaxed whitespace-pre-wrap break-words">
            <code>
              <span className="text-[var(--ink-muted)]">{`// P0982R1 / Lahav et al. (PLDI 2017) RC11 fix\n`}</span>
              <span className="text-[var(--ink)]">{`std::size_t b = bottom_.load(std::memory_order_relaxed) - 1;\n`}</span>
              {isBug ? (
                <span style={{ color: 'var(--signal-crit)' }}>
                  {`- bottom_.store(b, std::memory_order_relaxed); // breaks release seq!\n`}
                </span>
              ) : (
                <span style={{ color: 'var(--signal-ok)' }}>
                  {`+ bottom_.store(b, std::memory_order_release); // preserves release seq\n`}
                </span>
              )}
              <span className="text-[var(--ink-soft)]">{`std::atomic_thread_fence(std::memory_order_seq_cst);`}</span>
            </code>
          </pre>
        </div>
      </div>
    </div>
  );
}
