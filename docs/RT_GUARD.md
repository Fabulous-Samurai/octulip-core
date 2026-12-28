RT Guard — Client-Side Determinism Preconditions
RT Guard bundles everything we learned about making Windows machinesdeterministic into one C API. It ships inside octulip.dll — no extradependencies.

The API
int32_t octulip_rt_process_enter(void);void    octulip_rt_process_exit(void);int32_t octulip_rt_thread_enter(uint32_t core_hint);  // OCTULIP_RT_NO_CORE = skip pinvoid    octulip_rt_thread_exit(void);int32_t octulip_rt_probe_environment(OctulipRtEnvironment* out);int32_t octulip_rt_clock_begin(uint64_t* out_start_ovh);int32_t octulip_rt_clock_end(uint64_t start_ovh, uint64_t* out_end_ovh,                             OctulipRtDiagnosis* out_diag);int32_t octulip_rt_fingerprint_json(char* out, uint32_t cap);uint64_t octulip_rt_now_ns(void);
What process_enter does
Raises the process to HIGH_PRIORITY_CLASS
(expandable: working-set locking, power requests)
Call it once at application startup. It is idempotent.

What thread_enter does
Optionally pins the thread to a core (1ULL << core_hint)
Raises the thread to THREAD_PRIORITY_HIGHEST
Measured effect of the priority bump alone: OS wakeup latency halved(idle dispatch RTT p50 780ns -> 410ns on our reference machine).

The frequency diagnosis
We experimentally established that the Windows power API misreports actualcore frequency under Intel Speed Shift (it returns nominal while the machineruns 3x slower). RT Guard's clock diagnosis uses a reliable proxy instead:

The cost of an RDTSCP+LFENCE pair in TSC ticks measures the core-to-referenceclock ratio. Three regimes:

verdict = "nominal"           46-110 ticks   -> documented numbers applyverdict = "ramp-boosted"      start high, end low -> boost caught upverdict = "frequency-capped"  both high      -> power plan locked frequency
The fingerprint — your support shortcut
char buf[1024];octulip_rt_fingerprint_json(buf, sizeof(buf));// {"cores":14,"physical":12,"hybrid":1,"e_cores":10,"smt":1,//  "ns_per_tick":0.306,"freq_ratio_api":1.00,//  "ovh_start":45,"ovh_end":45,"freq":"nominal"}
Attach this JSON to every support ticket. It tells us your topology,timing calibration, and frequency regime before we ask a single question —Studio/Team tier tickets with fingerprints are fast-tracked.

Recommended integration pattern
// app start:octulip_rt_process_enter();// each RT-sensitive thread:octulip_rt_thread_enter(core_id);   // or OCTULIP_RT_NO_CORE// ... your frame loop ...octulip_rt_thread_exit();// app exit:octulip_rt_process_exit();
Note: the OctulipBridge.cs (Unity) calls process_enter and logs thefingerprint automatically.
