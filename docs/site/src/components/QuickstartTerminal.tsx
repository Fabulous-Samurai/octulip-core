import React, { useState } from 'react';
import { Check, Copy } from 'lucide-react';

type TabId = 'cmake' | 'vcpkg' | 'mcap' | 'preempt';

const COMMANDS: Record<TabId, { label: string; linux: string; windows: string; note: string }> = {
  cmake: {
    label: 'CMake / Header-Only',
    linux: `git clone https://github.com/Fabulous-Samurai/octulip-core.git
cmake -S octulip-core -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4 && ctest --test-dir build --output-on-failure`,
    windows: `git clone https://github.com/Fabulous-Samurai/octulip-core.git
cmake -S octulip-core -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4; ctest --test-dir build --output-on-failure`,
    note: 'Zero external dependencies required for Octulip::octulip_core (C++26).',
  },
  vcpkg: {
    label: 'vcpkg Overlay',
    linux: `vcpkg install octulip-core \\
  --overlay-ports=./octulip-core/packaging/vcpkg/ports \\
  --triplet=x64-linux`,
    windows: `vcpkg install octulip-core \`
  --overlay-ports=.\\octulip-core\\packaging\\vcpkg\\ports \`
  --triplet=x64-windows`,
    note: 'Pinned to v2.6.0 release tarball with real SHA512 and git-tree verification.',
  },
  mcap: {
    label: 'MCAP & Perfetto',
    linux: `./build/octulip_flight_dump_reader flight_dump.bin \\
  --out-mcap trace.mcap --out-pftrace trace.pftrace`,
    windows: `.\\build\\octulip_flight_dump_reader.exe flight_dump.bin \`
  --out-mcap trace.mcap --out-pftrace trace.pftrace`,
    note: 'Zero-dependency MCAP v0 (Foxglove/Lichtblick) and Perfetto (.pftrace) export.',
  },
  preempt: {
    label: 'PREEMPT_RT',
    linux: `sudo bash benchmarks/preempt_rt/run_preempt_rt_suite.sh \\
  --out-dir ./preempt_rt_results`,
    windows: `wsl -d Debian bash -lc \\
  'bash benchmarks/preempt_rt/run_preempt_rt_suite.sh --dry-run'`,
    note: 'Honestly flags NON_PREEMPT_RT on WSL2/VMs; runs rtla + perf c2c --double-cl on bare metal.',
  },
};

export default function QuickstartTerminal() {
  const [tab, setTab] = useState<TabId>('cmake');
  const [os, setOs] = useState<'linux' | 'windows'>('linux');
  const [copied, setCopied] = useState(false);

  const entry = COMMANDS[tab];
  const cmd = os === 'linux' ? entry.linux : entry.windows;

  const copyCmd = async () => {
    try {
      await navigator.clipboard.writeText(cmd);
      setCopied(true);
      window.setTimeout(() => setCopied(false), 1400);
    } catch {
      // Clipboard blocked in headless context
    }
  };

  return (
    <div className="aero-panel overflow-hidden">
      <div className="flex flex-wrap items-center justify-between gap-2 px-4 py-3 border-b border-[var(--border)] bg-[var(--bg-surface)]">
        <div className="flex flex-wrap gap-1.5" role="tablist" aria-label="Quickstart commands">
          {(Object.keys(COMMANDS) as TabId[]).map((id) => (
            <button
              key={id}
              type="button"
              role="tab"
              aria-selected={tab === id}
              className={`aero-btn font-mono-tech text-xs !min-h-[30px] !px-2.5 ${tab === id ? 'aero-btn-active' : ''}`}
              onClick={() => setTab(id)}
            >
              {COMMANDS[id].label}
            </button>
          ))}
        </div>

        <div className="flex items-center gap-1.5">
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[28px] !px-2 ${os === 'linux' ? 'aero-btn-active' : ''}`}
            onClick={() => setOs('linux')}
          >
            Linux / WSL2
          </button>
          <button
            type="button"
            className={`aero-btn font-mono-tech text-[11px] !min-h-[28px] !px-2 ${os === 'windows' ? 'aero-btn-active' : ''}`}
            onClick={() => setOs('windows')}
          >
            Windows PS
          </button>
          <button
            type="button"
            className="aero-btn font-mono-tech text-[11px] !min-h-[28px] !px-2.5"
            onClick={copyCmd}
            aria-label="Copy command"
          >
            {copied ? <Check size={13} aria-hidden="true" /> : <Copy size={13} aria-hidden="true" />}
            {copied ? 'Copied' : 'Copy'}
          </button>
        </div>
      </div>

      <pre className="p-5 m-0 overflow-x-auto bg-[var(--bg-canvas)] font-mono-tech text-xs md:text-[13px] leading-relaxed text-[var(--ink)]">
        <code>{cmd}</code>
      </pre>

      <div className="px-4 py-2.5 border-t border-[var(--border)] bg-[var(--bg-surface)] text-xs font-mono-tech text-[var(--ink-muted)]">
        {entry.note}
      </div>
    </div>
  );
}
