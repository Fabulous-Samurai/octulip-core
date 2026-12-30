------------------------------- MODULE ChaseLevDeque -------------------------------
EXTENDS Integers, Sequences, FiniteSets

\* ============================================================================
\* Chase-Lev Work-Stealing Deque — Refined Multi-Step Protocol (M3-B)
\*
\* Decomposes OwnerPop (OwnerPopDecBottom -> OwnerPopReadTop -> OwnerPopResolve)
\* and Steal (StealReadTop -> StealReadBottom -> StealCommit) matching
\* core/chase_lev_deque.h and verify/genmc_chase_lev.cpp.
\* ============================================================================

CONSTANTS
    Owner,
    Thieves,
    Tasks

VARIABLES
    deque,
    top,
    bottom,
    pushed,
    delivered,
    owner_pc,
    owner_b,
    owner_t,
    thief_pc,
    thief_t,
    thief_val

vars == <<deque, top, bottom, pushed, delivered,
          owner_pc, owner_b, owner_t, thief_pc, thief_t, thief_val>>

Init ==
    /\ deque = [i \in 0..20 |-> "EMPTY"]
    /\ top = 0
    /\ bottom = 0
    /\ pushed = {}
    /\ delivered = <<>>
    /\ owner_pc = "idle"
    /\ owner_b = 0
    /\ owner_t = 0
    /\ thief_pc = [t \in Thieves |-> "idle"]
    /\ thief_t = [t \in Thieves |-> 0]
    /\ thief_val = [t \in Thieves |-> "EMPTY"]

-----------------------------------------------------------------------------
Push(task) ==
    /\ owner_pc = "idle"
    /\ task \in Tasks
    /\ task \notin pushed
    /\ bottom < 20
    /\ deque' = [deque EXCEPT ![bottom] = task]
    /\ bottom' = bottom + 1
    /\ pushed' = pushed \cup {task}
    /\ UNCHANGED <<top, delivered, owner_pc, owner_b, owner_t,
                   thief_pc, thief_t, thief_val>>

-----------------------------------------------------------------------------
\* Decomposed OwnerPop: DecBottom -> ReadTop -> Resolve
OwnerPopDecBottom ==
    /\ owner_pc = "idle"
    /\ LET b == IF bottom = 0 THEN -1 ELSE bottom - 1 IN
       /\ bottom' = b
       /\ owner_b' = b
       /\ owner_pc' = "pop_read_top"
       /\ UNCHANGED <<deque, top, pushed, delivered, owner_t,
                      thief_pc, thief_t, thief_val>>

OwnerPopReadTop ==
    /\ owner_pc = "pop_read_top"
    /\ owner_t' = top
    /\ owner_pc' = "pop_resolve"
    /\ UNCHANGED <<deque, top, bottom, pushed, delivered, owner_b,
                   thief_pc, thief_t, thief_val>>

OwnerPopResolve ==
    /\ owner_pc = "pop_resolve"
    /\ IF owner_t > owner_b
       THEN /\ bottom' = owner_b + 1
            /\ owner_pc' = "idle"
            /\ UNCHANGED <<deque, top, pushed, delivered, owner_b, owner_t,
                           thief_pc, thief_t, thief_val>>
       ELSE IF owner_t < owner_b
            THEN /\ delivered' = Append(delivered, <<deque[owner_b], Owner>>)
                 /\ deque' = [deque EXCEPT ![owner_b] = "EMPTY"]
                 /\ owner_pc' = "idle"
                 /\ UNCHANGED <<top, bottom, pushed, owner_b, owner_t,
                                thief_pc, thief_t, thief_val>>
            ELSE \* Last-element race (owner_t = owner_b): CAS on top
                 /\ IF top = owner_t
                    THEN /\ top' = top + 1
                         /\ delivered' = Append(delivered, <<deque[owner_b], Owner>>)
                         /\ deque' = [deque EXCEPT ![owner_b] = "EMPTY"]
                    ELSE /\ UNCHANGED <<deque, top, delivered>>
                 /\ bottom' = owner_b + 1
                 /\ owner_pc' = "idle"
                 /\ UNCHANGED <<pushed, owner_b, owner_t, thief_pc, thief_t, thief_val>>

-----------------------------------------------------------------------------
\* Decomposed Steal: ReadTop -> ReadBottom -> Commit (CAS on top)
StealReadTop(t) ==
    /\ t \in Thieves
    /\ thief_pc[t] = "idle"
    /\ thief_t' = [thief_t EXCEPT ![t] = top]
    /\ thief_pc' = [thief_pc EXCEPT ![t] = "read_bottom"]
    /\ UNCHANGED <<deque, top, bottom, pushed, delivered,
                   owner_pc, owner_b, owner_t, thief_val>>

StealReadBottom(t) ==
    /\ t \in Thieves
    /\ thief_pc[t] = "read_bottom"
    /\ IF thief_t[t] >= bottom
       THEN /\ thief_pc' = [thief_pc EXCEPT ![t] = "idle"]
            /\ thief_val' = [thief_val EXCEPT ![t] = "EMPTY"]
       ELSE /\ thief_val' = [thief_val EXCEPT ![t] = deque[thief_t[t]]]
            /\ thief_pc' = [thief_pc EXCEPT ![t] = "try_cas"]
    /\ UNCHANGED <<deque, top, bottom, pushed, delivered,
                   owner_pc, owner_b, owner_t, thief_t>>

StealCommit(t) ==
    /\ t \in Thieves
    /\ thief_pc[t] = "try_cas"
    /\ IF top = thief_t[t]
       THEN /\ top' = top + 1
            /\ delivered' = Append(delivered, <<thief_val[t], t>>)
            /\ deque' = [deque EXCEPT ![thief_t[t]] = "EMPTY"]
       ELSE /\ UNCHANGED <<deque, top, delivered>>
    /\ thief_pc' = [thief_pc EXCEPT ![t] = "idle"]
    /\ thief_val' = [thief_val EXCEPT ![t] = "EMPTY"]
    /\ UNCHANGED <<bottom, pushed, owner_pc, owner_b, owner_t, thief_t>>

-----------------------------------------------------------------------------
Next ==
    \/ \E task \in Tasks : Push(task)
    \/ OwnerPopDecBottom
    \/ OwnerPopReadTop
    \/ OwnerPopResolve
    \/ \E t \in Thieves :
        \/ StealReadTop(t)
        \/ StealReadBottom(t)
        \/ StealCommit(t)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ (owner_pc = "idle" => top <= bottom)
    /\ (owner_pc # "idle" => top <= bottom + 1)
    /\ bottom <= 20
    /\ pushed \subseteq Tasks
    /\ owner_pc \in {"idle", "pop_read_top", "pop_resolve"}
    /\ \A t \in Thieves : thief_pc[t] \in {"idle", "read_bottom", "try_cas"}

UniqueHandover ==
    \A i, j \in 1..Len(delivered) :
        (i # j) => delivered[i][1] # delivered[j][1]

OnlyDeliveredPushed ==
    \A i \in 1..Len(delivered) : delivered[i][1] \in pushed

DeliveredSubset ==
    {delivered[i][1] : i \in 1..Len(delivered)} \subseteq pushed

=============================================================================
