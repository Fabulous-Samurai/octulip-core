----------------------- MODULE OctulipSupervisor -----------------------
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Pools,       \* {p0, p1}
    MaxEpoch     \* 4

Edges == 1..2
NoneTag == "None"

\* Petal states mirroring supervisor/memory_supervisor.hpp:
\*   0  = Empty (Uninitialized)
\*   1  = Writing (Feed)
\*   10 = Committing (Feed header/payload publication before Ready=2)
\*   2  = Ready
\*   3  = Reading (Grain)
\*   30 = CommittingGrain (Grain header publication before Harvested=4)
\*   4  = Harvested
\*   5  = Harvesting
\*   6  = Swapping (9-CAS Q3 neighbor pointer swap & clear)
\*   7  = BridgeLeased (kStateBridgeLeased)
ValidPetalStates == {0, 1, 10, 2, 3, 30, 4, 5, 6, 7}

VARIABLES
    feed_epoch,
    grain_epoch,
    harvest_epoch,
    petal_state,
    petal_leases,
    bridge_leases,
    acquiring_bridge,
    released_ahead,
    swap_partner

vars == <<feed_epoch, grain_epoch, harvest_epoch, petal_state,
          petal_leases, bridge_leases, acquiring_bridge,
          released_ahead, swap_partner>>

BankOf(epoch) == epoch % 3

BankOwner(st) ==
    CASE st = 0 -> "None"
      [] st \in {1, 10, 2} -> "Feed"
      [] st \in {3, 30} -> "Grain"
      [] OTHER -> "Harvest"

lagrange_reader ==
    [p \in Pools |-> \E b \in 0..2 : petal_state[p][b] = 7]

Init ==
    /\ feed_epoch       = [p \in Pools |-> 0]
    /\ grain_epoch      = [p \in Pools |-> 0]
    /\ harvest_epoch    = [p \in Pools |-> 0]
    /\ petal_state      = [p \in Pools |-> [b \in 0..2 |-> 0]]
    /\ petal_leases     = [p \in Pools |-> [b \in 0..2 |-> 0]]
    /\ bridge_leases    = [p \in Pools |-> 0]
    /\ acquiring_bridge = [p \in Pools |-> {}]
    /\ released_ahead   = [p \in Pools |-> {}]
    /\ swap_partner     = [p \in Pools |-> NoneTag]

-----------------------------------------------------------------------------
\* 1. Feed: 0 -> 1 -> 10 (Committing) -> 2 (Ready), advances feed_epoch on 2
BeginFeed(p) ==
    /\ feed_epoch[p] - harvest_epoch[p] < 2
    /\ feed_epoch[p] < MaxEpoch
    /\ LET b == BankOf(feed_epoch[p]) IN
       /\ petal_state[p][b] = 0
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 1]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

CommitFeedBegin(p) ==
    /\ feed_epoch[p] < MaxEpoch
    /\ LET b == BankOf(feed_epoch[p]) IN
       /\ petal_state[p][b] = 1
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 10]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

CommitFeedEnd(p) ==
    /\ feed_epoch[p] < MaxEpoch
    /\ LET b == BankOf(feed_epoch[p]) IN
       /\ petal_state[p][b] = 10
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 2]
       /\ feed_epoch' = [feed_epoch EXCEPT ![p] = @ + 1]
       /\ UNCHANGED <<grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

-----------------------------------------------------------------------------
\* 2. Grain: 2 -> 3 -> 30 (CommittingGrain) -> 4 (Harvested), advances grain_epoch on 4
BeginGrain(p) ==
    /\ grain_epoch[p] < feed_epoch[p]
    /\ LET b == BankOf(grain_epoch[p]) IN
       /\ petal_state[p][b] = 2
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 3]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

CommitGrainBegin(p) ==
    /\ grain_epoch[p] < feed_epoch[p]
    /\ LET b == BankOf(grain_epoch[p]) IN
       /\ petal_state[p][b] = 3
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 30]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

CommitGrainEnd(p) ==
    /\ grain_epoch[p] < feed_epoch[p]
    /\ LET b == BankOf(grain_epoch[p]) IN
       /\ petal_state[p][b] = 30
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 4]
       /\ grain_epoch' = [grain_epoch EXCEPT ![p] = @ + 1]
       /\ UNCHANGED <<feed_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

-----------------------------------------------------------------------------
\* 3. Standard Harvest: 4 -> 5 -> 6 (Q3 swap) -> 0 (blocked if bridge_leases[p] > 0)
BeginHarvest(p) ==
    /\ harvest_epoch[p] < grain_epoch[p]
    /\ LET b == BankOf(harvest_epoch[p]) IN
       /\ petal_state[p][b] = 4
       /\ petal_state' = [petal_state EXCEPT ![p][b] = 5]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead, swap_partner>>

BeginHarvestSwap(p) ==
    /\ harvest_epoch[p] < grain_epoch[p]
    /\ bridge_leases[p] = 0
    /\ swap_partner[p] = NoneTag
    /\ LET b == BankOf(harvest_epoch[p]) IN
       /\ petal_state[p][b] = 5
       /\ \/ /\ \E q \in Pools \ {p}, j \in 0..2 :
                   /\ petal_state[q][j] = 0
                   /\ petal_state' = [petal_state EXCEPT ![p][b] = 6, ![q][j] = 6]
                   /\ swap_partner' = [swap_partner EXCEPT ![p] = <<q, j>>]
          \/ /\ petal_state' = [petal_state EXCEPT ![p][b] = 6]
             /\ swap_partner' = swap_partner
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                      bridge_leases, acquiring_bridge, released_ahead>>

AdvanceEpoch(p, b) ==
    LET e1 == harvest_epoch[p] + 1
        b1 == BankOf(e1)
    IN IF b1 \in released_ahead[p]
       THEN <<harvest_epoch[p] + 2, released_ahead[p] \ {b1}>>
       ELSE <<harvest_epoch[p] + 1, released_ahead[p]>>

CompleteHarvestRelease(p) ==
    /\ harvest_epoch[p] < grain_epoch[p]
    /\ bridge_leases[p] = 0
    /\ LET b == BankOf(harvest_epoch[p])
           adv == AdvanceEpoch(p, b) IN
       /\ petal_state[p][b] = 6
       /\ petal_leases[p][b] = 0
       /\ IF swap_partner[p] = NoneTag
          THEN /\ petal_state' = [petal_state EXCEPT ![p][b] = 0]
               /\ swap_partner' = swap_partner
          ELSE LET q == swap_partner[p][1]
                   j == swap_partner[p][2] IN
               /\ petal_state' = [petal_state EXCEPT ![p][b] = 0, ![q][j] = 0]
               /\ swap_partner' = [swap_partner EXCEPT ![p] = NoneTag]
       /\ harvest_epoch' = [harvest_epoch EXCEPT ![p] = adv[1]]
       /\ released_ahead' = [released_ahead EXCEPT ![p] = adv[2]]
       /\ UNCHANGED <<feed_epoch, grain_epoch, petal_leases,
                      bridge_leases, acquiring_bridge>>

-----------------------------------------------------------------------------
\* 4. Lagrange Bridge Lease: pre-increment bridge_leases, CAS 4 -> 7, release 7 -> 6 -> 0 -> dec
BridgeAcquirePreInc(p, e) ==
    /\ e \in Edges \ acquiring_bridge[p]
    /\ \A b \in 0..2 : petal_leases[p][b] # e
    /\ bridge_leases[p] < 3
    /\ bridge_leases' = [bridge_leases EXCEPT ![p] = @ + 1]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![p] = @ \cup {e}]
    /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_state,
                   petal_leases, released_ahead, swap_partner>>

BridgeAcquireHit(p, e, b) ==
    /\ e \in acquiring_bridge[p]
    /\ b \in 0..2
    /\ petal_state[p][b] = 4
    /\ petal_state' = [petal_state EXCEPT ![p][b] = 7]
    /\ petal_leases' = [petal_leases EXCEPT ![p][b] = e]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![p] = @ \ {e}]
    /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, bridge_leases,
                   released_ahead, swap_partner>>

BridgeAcquireMiss(p, e) ==
    /\ e \in acquiring_bridge[p]
    /\ ~\E b \in 0..2 : petal_state[p][b] = 4
    /\ bridge_leases' = [bridge_leases EXCEPT ![p] = @ - 1]
    /\ acquiring_bridge' = [acquiring_bridge EXCEPT ![p] = @ \ {e}]
    /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_state,
                   petal_leases, released_ahead, swap_partner>>

BridgeReleaseBegin(p, e, b) ==
    /\ e \in Edges
    /\ b \in 0..2
    /\ petal_leases[p][b] = e
    /\ petal_state[p][b] = 7
    /\ \/ /\ swap_partner[p] = NoneTag
          /\ \E q \in Pools \ {p}, j \in 0..2 :
                /\ petal_state[q][j] = 0
                /\ petal_state' = [petal_state EXCEPT ![p][b] = 6, ![q][j] = 6]
                /\ swap_partner' = [swap_partner EXCEPT ![p] = <<q, j>>]
       \/ /\ petal_state' = [petal_state EXCEPT ![p][b] = 6]
          /\ swap_partner' = swap_partner
    /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, petal_leases,
                   bridge_leases, acquiring_bridge, released_ahead>>

BridgeReleaseEnd(p, e, b) ==
    /\ e \in Edges
    /\ b \in 0..2
    /\ petal_leases[p][b] = e
    /\ petal_state[p][b] = 6
    /\ IF swap_partner[p] = NoneTag
       THEN /\ petal_state' = [petal_state EXCEPT ![p][b] = 0]
            /\ swap_partner' = swap_partner
       ELSE LET q == swap_partner[p][1]
                j == swap_partner[p][2] IN
            /\ petal_state' = [petal_state EXCEPT ![p][b] = 0, ![q][j] = 0]
            /\ swap_partner' = [swap_partner EXCEPT ![p] = NoneTag]
    /\ petal_leases' = [petal_leases EXCEPT ![p][b] = 0]
    /\ bridge_leases' = [bridge_leases EXCEPT ![p] = @ - 1]
    /\ IF b = BankOf(harvest_epoch[p])
       THEN LET adv == AdvanceEpoch(p, b) IN
            /\ harvest_epoch' = [harvest_epoch EXCEPT ![p] = adv[1]]
            /\ released_ahead' = [released_ahead EXCEPT ![p] = adv[2]]
       ELSE /\ harvest_epoch' = harvest_epoch
            /\ released_ahead' = [released_ahead EXCEPT ![p] = @ \cup {b}]
    /\ UNCHANGED <<feed_epoch, grain_epoch, acquiring_bridge>>

Next ==
    \E p \in Pools :
        \/ BeginFeed(p)
        \/ CommitFeedBegin(p)
        \/ CommitFeedEnd(p)
        \/ BeginGrain(p)
        \/ CommitGrainBegin(p)
        \/ CommitGrainEnd(p)
        \/ BeginHarvest(p)
        \/ BeginHarvestSwap(p)
        \/ CompleteHarvestRelease(p)
        \/ \E e \in Edges :
            \/ BridgeAcquirePreInc(p, e)
            \/ BridgeAcquireMiss(p, e)
            \/ \E b \in 0..2 :
                \/ BridgeAcquireHit(p, e, b)
                \/ BridgeReleaseBegin(p, e, b)
                \/ BridgeReleaseEnd(p, e, b)

-----------------------------------------------------------------------------
\* INVARIANTS

TypeOK ==
    /\ \A p \in Pools :
        /\ feed_epoch[p] \in 0..MaxEpoch
        /\ grain_epoch[p] \in 0..MaxEpoch
        /\ harvest_epoch[p] \in 0..MaxEpoch
        /\ bridge_leases[p] \in 0..3
        /\ acquiring_bridge[p] \subseteq Edges
        /\ released_ahead[p] \subseteq 0..2
        /\ \A b \in 0..2 :
            /\ petal_state[p][b] \in ValidPetalStates
            /\ petal_leases[p][b] \in (0..2)

OrderInvariant ==
    \A p \in Pools :
        /\ feed_epoch[p] >= grain_epoch[p]
        /\ grain_epoch[p] >= harvest_epoch[p]

PhaseValid ==
    \A p \in Pools :
        /\ LET bf == BankOf(feed_epoch[p]) IN
           \/ petal_state[p][bf] \in {0, 1, 10, 2}
           \/ (\E q \in Pools \ {p} : swap_partner[q] = <<p, bf>> /\ petal_state[p][bf] = 6)
        /\ LET bg == BankOf(grain_epoch[p]) IN
           \/ petal_state[p][bg] \in {0, 1, 10, 2, 3, 30}
           \/ (\E q \in Pools \ {p} : swap_partner[q] = <<p, bg>> /\ petal_state[p][bg] = 6)
        /\ petal_state[p][BankOf(harvest_epoch[p])] \in ValidPetalStates

NoDataRaceInvariant ==
    \A p \in Pools :
        /\ (feed_epoch[p] > harvest_epoch[p] =>
                BankOf(feed_epoch[p]) /= BankOf(harvest_epoch[p]))
        /\ (lagrange_reader[p] =>
                BankOwner(petal_state[p][BankOf(harvest_epoch[p])]) = "Harvest")
        /\ PhaseValid

BackpressureInvariant ==
    \A p \in Pools :
        feed_epoch[p] - harvest_epoch[p] <= 2

LagrangeSafetyInvariant ==
    \A p \in Pools :
        lagrange_reader[p] =>
            (\E b \in 0..2 : BankOwner(petal_state[p][b]) = "Harvest")

ReaderFreezesBank ==
    \A p \in Pools :
        lagrange_reader[p] =>
            BankOwner(petal_state[p][BankOf(harvest_epoch[p])]) = "Harvest"

NoPrematureHarvestOnLeased ==
    \A p \in Pools :
        /\ \A b \in 0..2 :
            /\ (petal_leases[p][b] > 0 => petal_state[p][b] \in {6, 7})
            /\ (petal_state[p][b] = 7 => petal_leases[p][b] > 0 /\ bridge_leases[p] > 0)
        /\ bridge_leases[p] >= Cardinality({b \in 0..2 : petal_leases[p][b] > 0})

Spec == Init /\ [][Next]_vars

=============================================================================
