Determinism: What We Promise and How We Prove It
The three-layer contract
Octulip makes one hard claim: every task runs exactly once, to exactly oneconsumer. This is not a slogan — it's enforced at three independent layers:

Layer 1 — Stress testing
BulkStress_NoDuplication_1M submits 1,000,000 tasks with per-task-id executioncounters. After completion, every task's counter is scanned individually:a count of 0 means a task was lost, a count above 1 means it executed twice.These catch different bug classes and both are gated to zero. Record acrossdevelopment: 10M+ tasks scanned, zero lost, zero duplicated.

Layer 2 — Gated WCET harness
tests/benchmark_wcet.cpp measures every hot-path component with RDTSCP+LFENCEcycle timing and reports percentiles (p50 through p99.99), not averages.Every metric is bound by a gate calibrated from measurement records —exceeding a gate is always a real regression signal, never environment noise(see Frequency Diagnosis below).

Layer 3 — Formal verification (TLA+)
The Chase-Lev deque and supervisor state machines are exhaustivelystate-space-verified with TLC. See FORMAL_VERIFICATION.md for the dual-modelproof, including the counterexample that reproduces a real historical bug.

The measured numbers (reference machine)
Intel Core Ultra 7 255U (hybrid: 2P + 8E + 2LP-E), Windows 11 desktop,Release build, 8 workers. Full methodology in README.md.

Component	p50	p99	p99.99
Allocator — no-clear flip	29.7 ns	31.6 ns	36.5 ns
Allocator — clear flip	62.5 ns	69.5 ns	~500 ns
HardenedCodec (AES-NI mask)	49.0 ns	50.6 ns	50.9 ns
AI Bandit choose (8 arms, 16 dims)	142.5 ns	151.7 ns	—
Idle dispatch RTT	0.42 us	0.75 us	0.92 us
Engine throughput	9.2-10.1M tasks/s		
Known limits — read this
The p99.99 band is the operating system's budget, not ours. On desktopWindows, DPCs, SMI, and thread preemption inject 4-170us outliers. Thesedisappear with dedicated/isolated cores — the RT Guard profile applies thosepreconditions for you.

Hybrid island delta: P-core vs E-core wakeup differs by ~25% (measured).AUTO policy places workers on E-cores for homogeneity.

Frequency diagnosis — why your numbers might differ
Modern CPUs ramp and throttle. We learned the hard way that the Windows powerAPI misreports actual core frequency under Intel Speed Shift. Octulip uses abetter proxy: the cost of an RDTSCP+LFENCE pair in TSC ticks is a directmeasure of core-vs-reference-clock ratio.

Three regimes, automatically detected:

Regime	clock-ovh (ticks)	Meaning
Nominal	46-110	Full speed — document numbers apply
Ramp	120-180	Boost catching up — numbers still valid
Cap	198-295+	Power plan locked the frequency — gates widen 3x
When capped, the harness runs under a [LOWFREQ] badge: the numbers are stilla valid regression detector, just not comparable to the reference table.The RT Guard API exposes this diagnosis to your application.
