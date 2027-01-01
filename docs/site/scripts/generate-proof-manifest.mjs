import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const siteDir = path.resolve(__dirname, '..');
const repoRoot = path.resolve(siteDir, '../..');
const leanDir = path.join(repoRoot, 'verify', 'lean4', 'OctulipCore');
const specsDir = path.join(repoRoot, 'specs');
const outPath = path.join(siteDir, 'src', 'data', 'proofs.json');

if (!fs.existsSync(leanDir) && fs.existsSync(outPath)) {
  console.log('[proof-manifest] verify/lean4 not found; keeping existing proofs.json');
  process.exit(0);
}

const leanFiles = fs.existsSync(leanDir)
  ? fs.readdirSync(leanDir).filter((f) => f.endsWith('.lean')).sort()
  : [];

const leanModules = leanFiles.map((file) => {
  const full = path.join(leanDir, file);
  const text = fs.readFileSync(full, 'utf8');
  const lines = text.split(/\r?\n/);
  const theoremNames = [];
  for (const line of lines) {
    const m = line.match(/^\s*(?:theorem|lemma)\s+([A-Za-z0-9_'.]+)/);
    if (m) theoremNames.push(m[1]);
  }
  const hasSorry = /\bsorry\b/.test(text);
  const hasAxiom = /^\s*axiom\s+/m.test(text);
  const isPrivate = file === 'LicenseV2.lean';
  return {
    id: `lean-${file.replace(/\.lean$/, '').toLowerCase()}`,
    engine: 'Lean 4',
    name: file.replace(/\.lean$/, ''),
    path: `verify/lean4/OctulipCore/${file}`,
    scope: isPrivate ? 'Private / Commercial' : 'Open-Core',
    status: hasSorry || hasAxiom ? 'WARN' : 'PASS',
    count: theoremNames.length,
    metric: `${theoremNames.length} theorems`,
    sample: theoremNames.slice(0, 6),
    summary: isPrivate
      ? 'Commercial license key structure & Ed25519 verification invariants (outside AGPL-3.0 open-core boundary).'
      : `Machine-checked Lean 4 module (${hasSorry ? 'sorry found' : '0 sorry'}, ${hasAxiom ? 'custom axiom' : '0 custom axioms'}).`,
  };
});

const openCoreLeanCount = leanModules
  .filter((m) => m.scope === 'Open-Core')
  .reduce((acc, m) => acc + m.count, 0);
const privateLeanCount = leanModules
  .filter((m) => m.scope !== 'Open-Core')
  .reduce((acc, m) => acc + m.count, 0);

const tlaSpecs = [
  {
    id: 'tla-supervisor',
    engine: 'TLA+/TLC2',
    name: 'OctulipSupervisor',
    path: 'specs/OctulipSupervisor.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 6049,
    metric: '6,049 states · 1,764 distinct · d=33',
    sample: ['TypeOK', 'MutualExclusion', 'NoLostBank'],
    summary: 'Triple-buffered Tulip state machine safety & Q3 bridge lease invariants.',
  },
  {
    id: 'tla-protocol',
    engine: 'TLA+/TLC2',
    name: 'OctulipProtocol',
    path: 'specs/OctulipProtocol.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 2355,
    metric: '2,355 states · 853 distinct · d=11',
    sample: ['WindowInBounds', 'OrderedCommit'],
    summary: 'ReorderBuffer sliding window commit order and stale-slot eviction.',
  },
  {
    id: 'tla-fractal',
    engine: 'TLA+/TLC2',
    name: 'FractalPingPong',
    path: 'specs/FractalPingPong.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 152800,
    metric: '152,800 states · 29,791 distinct · d=30',
    sample: ['NoTear', 'BoundedTurn'],
    summary: 'Fractal alternating buffer handoff safety across producer/consumer phases.',
  },
  {
    id: 'tla-orbit',
    engine: 'TLA+/TLC2',
    name: 'AtomicOrbitModel',
    path: 'specs/AtomicOrbitModel.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 4321,
    metric: '4,321 states · 900 distinct · d=13',
    sample: ['OrbitSafety', 'ZeroDeadlock'],
    summary: 'Atomic state orbit progression and bounded recovery verification.',
  },
  {
    id: 'tla-hannibal',
    engine: 'TLA+/TLC2',
    name: 'HannibalBarca',
    path: 'specs/HannibalBarca.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 45,
    metric: '45 states · 12 distinct · d=5',
    sample: ['ControlSafety'],
    summary: 'Small bounded coordination check verifying deterministic phase gates.',
  },
  {
    id: 'tla-chaselev',
    engine: 'TLA+/TLC2',
    name: 'ChaseLevDeque',
    path: 'specs/ChaseLevDeque.tla',
    scope: 'Open-Core',
    status: 'PASS',
    count: 1597,
    metric: '1,597 states · 928 distinct · d=7',
    sample: ['NoDuplicatePop', 'NoLostItem'],
    summary: 'Work-stealing deque protocol verified after release-sequence fix.',
  },
  {
    id: 'tla-chaselev-buggy',
    engine: 'TLA+/TLC2',
    name: 'ChaseLevBuggy (Negative Control)',
    path: 'specs/ChaseLevBuggy.tla',
    scope: 'Open-Core',
    status: 'NEG_CTRL',
    count: 25,
    metric: '25 states · exit 12 (CI #52258684740)',
    sample: ['ExpectedViolation'],
    summary: 'Deliberately broken model proving TLC2 actively catches safety violations.',
  },
].filter((spec) => !fs.existsSync(specsDir) || fs.existsSync(path.join(repoRoot, spec.path)));

const genmcDrivers = [
  {
    id: 'genmc-chaselev',
    engine: 'GenMC RC11',
    name: 'ChaseLevDeque (P0982R1 fix)',
    path: 'verify/genmc_chase_lev.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 10,
    metric: 'Caught in 10 execs / 0.15 s → Fixed',
    sample: ['push()', 'pop() release', 'steal() seq_cst'],
    summary: 'Real C++20/RC11 release-sequence violation caught by GenMC v0.20.0 (run 52590194649) and fixed with memory_order_release.',
  },
  {
    id: 'genmc-spsc-tulip',
    engine: 'GenMC RC11',
    name: 'SpscTulipSupervisor',
    path: 'verify/genmc_spsc_tulip.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 42986,
    metric: '42,986 executions · 0 violations',
    sample: ['grant_feed_slot', 'commit_grain', 'release_harvest_slot'],
    summary: 'Exhaustive RC11 verification of the 0-RMW single-owner triple-buffered supervisor.',
  },
  {
    id: 'genmc-single-hop',
    engine: 'GenMC RC11',
    name: 'SingleHopRing (56B)',
    path: 'verify/genmc_single_hop.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 50,
    metric: '50 executions · 0 violations',
    sample: ['push(item)', 'pop(out)'],
    summary: 'Inline-turn 64B cache-line ring handoff under RC11 acquire/release semantics.',
  },
  {
    id: 'genmc-seqlock',
    engine: 'GenMC RC11',
    name: 'Seqlock<T> (word-atomic)',
    path: 'verify/genmc_seqlock.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 1,
    metric: 'CI verified · 0 torn reads',
    sample: ['publish()', 'try_read()', 'read()'],
    summary: 'Word-by-word atomic payload transfer proving zero-UB non-tearing reads.',
  },
  {
    id: 'genmc-spsc',
    engine: 'GenMC RC11',
    name: 'FixedSpscRing',
    path: 'verify/genmc_spsc.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 1,
    metric: 'CI verified · 0 violations',
    sample: ['try_push()', 'try_pop()'],
    summary: 'Wait-free SPSC telemetry queue verified under RC11 weak memory model.',
  },
];

const rtsanChecks = [
  {
    id: 'rtsan-hotpaths',
    engine: 'Clang 20 RTSan',
    name: '7 Non-Blocking Hot Paths',
    path: 'tests/test_rtsan_hotpaths.cpp',
    scope: 'Open-Core',
    status: 'PASS',
    count: 7,
    metric: 'CI #53196185083 · 29 s · 0 traps',
    sample: ['SpscTulipSupervisor', 'OctahedralMemorySupervisor', 'SingleHopRing', 'Seqlock', 'ReorderBuffer', 'FlightRecorder', 'PetalSlabView'],
    summary: 'All 7 core hot paths pass -fsanitize=realtime inside [[clang::nonblocking]] scopes (256 iterations each).',
  },
  {
    id: 'rtsan-neg-trap',
    engine: 'Clang 20 RTSan',
    name: 'Intentional malloc Trap (Negative Control)',
    path: '.github/workflows/rtsan.yml',
    scope: 'Open-Core',
    status: 'NEG_CTRL',
    count: 1,
    metric: 'Trapped RealtimeSanitizer violation',
    sample: ['--trigger-intentional-violation'],
    summary: 'Confirms RTSan actively aborts on std::malloc inside [[clang::nonblocking]] (prevents false-green CI).',
  },
];

const manifest = {
  generatedAt: new Date().toISOString(),
  version: '2.6.0',
  summary: {
    leanOpenCoreTheorems: openCoreLeanCount,
    leanPrivateTheorems: privateLeanCount,
    leanTotalTheorems: openCoreLeanCount + privateLeanCount,
    leanOpenCoreModules: leanModules.filter((m) => m.scope === 'Open-Core').length,
    leanTotalModules: leanModules.length,
    tlaSpecsCount: tlaSpecs.length,
    genmcDriversCount: genmcDrivers.length,
    rtsanPathsCount: 7,
    rtsanRunId: '53196185083',
  },
  entries: [...leanModules, ...tlaSpecs, ...genmcDrivers, ...rtsanChecks],
};

fs.mkdirSync(path.dirname(outPath), { recursive: true });
fs.writeFileSync(outPath, JSON.stringify(manifest, null, 2) + '\n', 'utf8');
console.log(
  `[proof-manifest] wrote ${manifest.entries.length} entries (Lean open-core=${openCoreLeanCount}, private=${privateLeanCount}, total=${openCoreLeanCount + privateLeanCount})`
);
