Formal Verification (TLA+ / TLC)
Octulip's concurrency core is not only tested — it is model-checked.Seven TLA+ modules under specs/ were exhaustively state-space-verified withthe TLC model checker. The modules and their configurations are included inthis package's proof/tla+/ folder. Run them yourself.

What was verified
Model	Verified contract	Result
OctulipSupervisor	PhaseValid, ReaderFreezesBank, Backpressure	clean
OctulipProtocol	InOrderDelivery, DeliveryIsPrefix, WindowBound	clean
FractalPingPong	Capacity, NoOverRead, InactiveClean	clean
AtomicOrbitModel	NoBlindIsolation (incl. adversarial poisoning)	clean
HannibalBarca	Isolation + EventuallyHeals (liveness)	clean
ChaseLevDeque (post-fix)	UniqueHandover	clean
ChaseLevBuggy (deliberately broken)	UniqueHandover VIOLATED	counterexample
The dual-model proof — our signature
Two Chase-Lev models ship together, and they tell one story from two sides:

The correct model (ChaseLevDeque.tla) abstracts our fixed implementation.TLC exhaustively explores all interleavings of one owner and three thievespushing/popping/stealing, and confirms: every task is handed over exactlyonce, to exactly one consumer (UniqueHandover invariant).

The buggy model (ChaseLevBuggy.tla) encodes a real bug from our owndevelopment history: in the owner pop's last-element CAS race, the losingpath restored bottom as "current top + 1" instead of the original value —creating a phantom slot. TLC's counterexample:

State 2: phantom = TRUE, pushed = 0, distributed = 0State 3: distributed = 1Error: Invariant UniqueHandover is violated.
A task dispatched while zero tasks were pushed — the mathematical essenceof the phantom-bottom bug. In production this manifested as 20,003 executionsof 20,000 submitted tasks (caught by our burst EXPECT_EQ gate), theneradicated by the fix and verified: 10M+ tasks scanned afterwards, zerolost, zero duplicated.

Why this matters to you
Lock-free code bugs are not found by code review — they hide in instructioninterleavings that may occur once in millions of operations. Testing samplesinterleavings; model checking explores them exhaustively within themodeled bounds. The combination of both is the strongest correctnessstatement a lock-free implementation can make.

Running the models yourself
cd proof/tla+/java -cp tla2tools.jar tlc2.TLC -config ChaseLev.cfg ChaseLevDeque.tlajava -cp tla2tools.jar tlc2.TLC -config ChaseLevBuggy.cfg ChaseLevBuggy.tla
Expected: the first completes clean; the second reports"Invariant UniqueHandover is violated" with a 7-state counterexample.
