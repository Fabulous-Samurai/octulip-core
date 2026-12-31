---------------------- MODULE OctulipSupervisorTrace ----------------------
EXTENDS Json, IOUtils, TLC, Sequences, Integers, FiniteSets

\* ============================================================================
\* OctahedralMemorySupervisor — Runtime NDJSON Trace Validation Spec
\*
\* Standalone trace-validation state model over Pools 0..7, Petals 0..2,
\* Edges 1..3 matching C++ linear petal selection, concurrent multi-petal
\* occupancy, Q3 neighbor swaps, and Lagrange bridge lease/release semantics.
\* ============================================================================

TraceFile == IOEnv.TRACE_PATH
Trace == ndJsonDeserialize(TraceFile)

ASSUME Len(Trace) > 0

Pools == 0..7
Petals == 0..2
Edges == 1..3
NoneTag == "None"
ValidPetalStates == {0, 1, 10, 2, 3, 30, 4, 5, 6, 7}

Q3Neighbors(p) ==
    CASE p = 0 -> {1, 2, 4}
      [] p = 1 -> {0, 3, 5}
      [] p = 2 -> {0, 3, 6}
      [] p = 3 -> {1, 2, 7}
      [] p = 4 -> {0, 5, 6}
      [] p = 5 -> {1, 4, 7}
      [] p = 6 -> {2, 4, 7}
      [] OTHER -> {3, 5, 6}

BankOwner(st) ==
    CASE st = 0 -> "None"
      [] st \in {1, 10, 2} -> "Feed"
      [] st \in {3, 30} -> "Grain"
      [] OTHER -> "Harvest"

VARIABLES
    petal_state,
    petal_leases,
    bridge_leases,
    acquiring_bridge,
    swap_partner,
    l

trace_vars == <<petal_state, petal_leases, bridge_leases,
                acquiring_bridge, swap_partner, l>>

lagrange_reader ==
    [p \in Pools |-> \E b \in Petals : petal_state[p][b] = 7]

TraceInit ==
    /\ petal_state      = [p \in Pools |-> [b \in Petals |-> 0]]
    /\ petal_leases     = [p \in Pools |-> [b \in Petals |-> 0]]
    /\ bridge_leases    = [p \in Pools |-> 0]
    /\ acquiring_bridge = [p \in Pools |-> {}]
    /\ swap_partner     = [p \in Pools |-> [b \in Petals |-> NoneTag]]
    /\ l = 1

-----------------------------------------------------------------------------
MatchBeginFeed(ev) ==
    /\ ev.event = "BeginFeed"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 1
    /\ petal_state[ev.pool][ev.petal] = 0
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 1]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchCommitFeedBegin(ev) ==
    /\ ev.event = "CommitFeedBegin"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 10
    /\ petal_state[ev.pool][ev.petal] = 1
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 10]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchCommitFeedEnd(ev) ==
    /\ ev.event = "CommitFeedEnd"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 2
    /\ petal_state[ev.pool][ev.petal] = 10
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 2]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchBeginGrain(ev) ==
    /\ ev.event = "BeginGrain"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 3
    /\ petal_state[ev.pool][ev.petal] = 2
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 3]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchCommitGrainBegin(ev) ==
    /\ ev.event = "CommitGrainBegin"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 30
    /\ petal_state[ev.pool][ev.petal] = 3
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 30]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchCommitGrainEnd(ev) ==
    /\ ev.event = "CommitGrainEnd"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 4
    /\ petal_state[ev.pool][ev.petal] = 30
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 4]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchBeginHarvest(ev) ==
    /\ ev.event = "BeginHarvest"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 5
    /\ petal_state[ev.pool][ev.petal] = 4
    /\ petal_leases[ev.pool][ev.petal] = 0
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 5]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge, swap_partner>>

MatchBeginHarvestSwap(ev) ==
    /\ ev.event = "BeginHarvestSwap"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 6
    /\ bridge_leases[ev.pool] = 0
    /\ petal_leases[ev.pool][ev.petal] = 0
    /\ petal_state[ev.pool][ev.petal] = 5
    /\ swap_partner[ev.pool][ev.petal] = NoneTag
    /\ IF ev.swap_pool = -1
       THEN /\ ev.swap_petal = -1
            /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 6]
            /\ swap_partner' = swap_partner
       ELSE /\ ev.swap_pool \in Q3Neighbors(ev.pool)
            /\ ev.swap_petal \in Petals
            /\ petal_state[ev.swap_pool][ev.swap_petal] = 0
            /\ petal_state' = [petal_state EXCEPT
                                ![ev.pool][ev.petal] = 6,
                                ![ev.swap_pool][ev.swap_petal] = 6]
            /\ swap_partner' = [swap_partner EXCEPT
                                ![ev.pool][ev.petal] = <<ev.swap_pool, ev.swap_petal>>]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge>>

MatchCompleteHarvestRelease(ev) ==
    /\ ev.event = "CompleteHarvestRelease"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.state = 0
    /\ petal_state[ev.pool][ev.petal] = 6
    /\ petal_leases[ev.pool][ev.petal] = 0
    /\ IF ev.swap_pool = -1
       THEN /\ ev.swap_petal = -1
            /\ swap_partner[ev.pool][ev.petal] = NoneTag
            /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 0]
            /\ swap_partner' = swap_partner
       ELSE /\ swap_partner[ev.pool][ev.petal] = <<ev.swap_pool, ev.swap_petal>>
            /\ petal_state' = [petal_state EXCEPT
                                ![ev.pool][ev.petal] = 0,
                                ![ev.swap_pool][ev.swap_petal] = 0]
            /\ swap_partner' = [swap_partner EXCEPT ![ev.pool][ev.petal] = NoneTag]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge>>

MatchBridgeAcquirePreInc(ev) ==
    /\ ev.event = "BridgeAcquirePreInc"
    /\ ev.pool \in Pools
    /\ ev.petal = -1
    /\ ev.edge \in Edges
    /\ ev.state = 0
    /\ ev.edge \notin acquiring_bridge[ev.pool]
    /\ \A b \in Petals : petal_leases[ev.pool][b] # ev.edge
    /\ bridge_leases' = [bridge_leases EXCEPT ![ev.pool] = @ + 1]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![ev.pool] = @ \cup {ev.edge}]
    /\ bridge_leases'[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_state, petal_leases, swap_partner>>

MatchBridgeAcquireHit(ev) ==
    /\ ev.event = "BridgeAcquireHit"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.edge \in Edges
    /\ ev.state = 7
    /\ ev.edge \in acquiring_bridge[ev.pool]
    /\ petal_state[ev.pool][ev.petal] = 4
    /\ petal_leases[ev.pool][ev.petal] = 0
    /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 7]
    /\ petal_leases' = [petal_leases EXCEPT ![ev.pool][ev.petal] = ev.edge]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![ev.pool] = @ \ {ev.edge}]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<bridge_leases, swap_partner>>

MatchBridgeAcquireMiss(ev) ==
    /\ ev.event = "BridgeAcquireMiss"
    /\ ev.pool \in Pools
    /\ ev.petal = -1
    /\ ev.edge \in Edges
    /\ ev.state = 0
    /\ ev.edge \in acquiring_bridge[ev.pool]
    /\ ~\E b \in Petals : petal_state[ev.pool][b] = 4
    /\ bridge_leases[ev.pool] > 0
    /\ bridge_leases' = [bridge_leases EXCEPT ![ev.pool] = @ - 1]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![ev.pool] = @ \ {ev.edge}]
    /\ bridge_leases'[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_state, petal_leases, swap_partner>>

MatchBridgeReleaseBegin(ev) ==
    /\ ev.event = "BridgeReleaseBegin"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.edge \in Edges
    /\ ev.state = 6
    /\ petal_leases[ev.pool][ev.petal] = ev.edge
    /\ petal_state[ev.pool][ev.petal] = 7
    /\ swap_partner[ev.pool][ev.petal] = NoneTag
    /\ IF ev.swap_pool = -1
       THEN /\ ev.swap_petal = -1
            /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 6]
            /\ swap_partner' = swap_partner
       ELSE /\ ev.swap_pool \in Q3Neighbors(ev.pool)
            /\ ev.swap_petal \in Petals
            /\ petal_state[ev.swap_pool][ev.swap_petal] = 0
            /\ petal_state' = [petal_state EXCEPT
                                ![ev.pool][ev.petal] = 6,
                                ![ev.swap_pool][ev.swap_petal] = 6]
            /\ swap_partner' = [swap_partner EXCEPT
                                ![ev.pool][ev.petal] = <<ev.swap_pool, ev.swap_petal>>]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<petal_leases, bridge_leases, acquiring_bridge>>

MatchBridgeReleaseEnd(ev) ==
    /\ ev.event = "BridgeReleaseEnd"
    /\ ev.pool \in Pools
    /\ ev.petal \in Petals
    /\ ev.edge \in Edges
    /\ ev.state = 0
    /\ petal_leases[ev.pool][ev.petal] = ev.edge
    /\ petal_state[ev.pool][ev.petal] = 6
    /\ bridge_leases[ev.pool] > 0
    /\ IF ev.swap_pool = -1
       THEN /\ ev.swap_petal = -1
            /\ swap_partner[ev.pool][ev.petal] = NoneTag
            /\ petal_state' = [petal_state EXCEPT ![ev.pool][ev.petal] = 0]
            /\ swap_partner' = swap_partner
       ELSE /\ swap_partner[ev.pool][ev.petal] = <<ev.swap_pool, ev.swap_petal>>
            /\ petal_state' = [petal_state EXCEPT
                                ![ev.pool][ev.petal] = 0,
                                ![ev.swap_pool][ev.swap_petal] = 0]
            /\ swap_partner' = [swap_partner EXCEPT ![ev.pool][ev.petal] = NoneTag]
    /\ petal_leases' = [petal_leases EXCEPT ![ev.pool][ev.petal] = 0]
    /\ bridge_leases' = [bridge_leases EXCEPT ![ev.pool] = @ - 1]
    /\ petal_state'[ev.pool][ev.petal] = ev.state
    /\ bridge_leases'[ev.pool] = ev.bridge_leases
    /\ l' = l + 1
    /\ UNCHANGED <<acquiring_bridge>>

-----------------------------------------------------------------------------
TraceNext ==
    /\ l <= Len(Trace)
    /\ LET ev == Trace[l] IN
       \/ MatchBeginFeed(ev)
       \/ MatchCommitFeedBegin(ev)
       \/ MatchCommitFeedEnd(ev)
       \/ MatchBeginGrain(ev)
       \/ MatchCommitGrainBegin(ev)
       \/ MatchCommitGrainEnd(ev)
       \/ MatchBeginHarvest(ev)
       \/ MatchBeginHarvestSwap(ev)
       \/ MatchCompleteHarvestRelease(ev)
       \/ MatchBridgeAcquirePreInc(ev)
       \/ MatchBridgeAcquireHit(ev)
       \/ MatchBridgeAcquireMiss(ev)
       \/ MatchBridgeReleaseBegin(ev)
       \/ MatchBridgeReleaseEnd(ev)

Done ==
    /\ l = Len(Trace) + 1
    /\ UNCHANGED trace_vars

Next == TraceNext \/ Done

Spec == TraceInit /\ [][Next]_trace_vars /\ WF_trace_vars(TraceNext)

-----------------------------------------------------------------------------
TypeOK ==
    /\ l \in 1..(Len(Trace) + 1)
    /\ \A p \in Pools :
        /\ bridge_leases[p] \in 0..8
        /\ acquiring_bridge[p] \subseteq Edges
        /\ \A b \in Petals :
            /\ petal_state[p][b] \in ValidPetalStates
            /\ petal_leases[p][b] \in 0..3

LagrangeSafetyInvariant ==
    \A p \in Pools :
        lagrange_reader[p] =>
            (\E b \in Petals : BankOwner(petal_state[p][b]) = "Harvest")

ReaderFreezesBank ==
    \A p \in Pools :
        bridge_leases[p] > 0 =>
            (acquiring_bridge[p] # {}
             \/ \E b \in Petals : petal_state[p][b] \in {6, 7} /\ petal_leases[p][b] > 0)

NoPrematureHarvestOnLeased ==
    \A p \in Pools :
        /\ \A b \in Petals :
            /\ (petal_leases[p][b] > 0 => petal_state[p][b] \in {6, 7})
            /\ (petal_state[p][b] = 7 => petal_leases[p][b] > 0 /\ bridge_leases[p] > 0)
        /\ bridge_leases[p] >= Cardinality({b \in Petals : petal_leases[p][b] > 0})

TraceFullyMatched ==
    Len(Trace) > 0 /\ <>(l > Len(Trace))

=============================================================================
