--------------------------- MODULE ChaseLevTrace ---------------------------
EXTENDS Json, IOUtils, TLC, Sequences, Integers, FiniteSets

\* ============================================================================
\* Chase-Lev Work-Stealing Deque — Runtime NDJSON Trace Validation Spec
\*
\* Reads NDJSON runtime trace from environment variable TRACE_PATH via IOEnv.
\* Rejects empty traces, invalid transitions, top/bottom state mismatches,
\* duplicate handovers (UniqueHandover), or unpushed deliveries.
\* ============================================================================

TraceFile == IOEnv.TRACE_PATH
Trace == ndJsonDeserialize(TraceFile)

ASSUME Len(Trace) > 0

Tasks == { Trace[i].task : i \in { j \in 1..Len(Trace) : Trace[j].task # 0 } }
Thieves == { Trace[i].actor : i \in { j \in 1..Len(Trace) : Trace[j].actor # "owner" } } \cup {"thief1"}
MaxSlot == Len(Trace)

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
    thief_val,
    l

trace_vars == <<deque, top, bottom, pushed, delivered,
                owner_pc, owner_b, owner_t, thief_pc, thief_t, thief_val, l>>

TraceInit ==
    /\ deque = [i \in 0..MaxSlot |-> 0]
    /\ top = 0
    /\ bottom = 0
    /\ pushed = {}
    /\ delivered = <<>>
    /\ owner_pc = "idle"
    /\ owner_b = 0
    /\ owner_t = 0
    /\ thief_pc = [t \in Thieves |-> "idle"]
    /\ thief_t = [t \in Thieves |-> 0]
    /\ thief_val = [t \in Thieves |-> 0]
    /\ l = 1

-----------------------------------------------------------------------------
MatchPush(ev) ==
    /\ ev.event = "Push"
    /\ ev.actor = "owner"
    /\ owner_pc = "idle"
    /\ ev.task \in Tasks
    /\ ev.task \notin pushed
    /\ ev.b = bottom
    /\ ev.won = TRUE
    /\ bottom < MaxSlot
    /\ deque' = [deque EXCEPT ![bottom] = ev.task]
    /\ bottom' = bottom + 1
    /\ pushed' = pushed \cup {ev.task}
    /\ top' = top
    /\ top' = ev.top
    /\ bottom' = ev.bottom
    /\ l' = l + 1
    /\ UNCHANGED <<delivered, owner_pc, owner_b, owner_t,
                   thief_pc, thief_t, thief_val>>

MatchOwnerPopDecBottom(ev) ==
    /\ ev.event = "OwnerPopDecBottom"
    /\ ev.actor = "owner"
    /\ owner_pc = "idle"
    /\ LET b == bottom - 1 IN
       /\ ev.b = b
       /\ ev.won = FALSE
       /\ ev.task = 0
       /\ bottom' = b
       /\ owner_b' = b
       /\ owner_pc' = "pop_read_top"
       /\ top' = top
       /\ top' = ev.top
       /\ bottom' = ev.bottom
       /\ l' = l + 1
       /\ UNCHANGED <<deque, pushed, delivered, owner_t,
                      thief_pc, thief_t, thief_val>>

MatchOwnerPopReadTop(ev) ==
    /\ ev.event = "OwnerPopReadTop"
    /\ ev.actor = "owner"
    /\ owner_pc = "pop_read_top"
    /\ ev.b = owner_b
    /\ ev.t = top
    /\ ev.won = FALSE
    /\ ev.task = 0
    /\ owner_t' = top
    /\ owner_pc' = "pop_resolve"
    /\ top = ev.top
    /\ bottom = ev.bottom
    /\ l' = l + 1
    /\ UNCHANGED <<deque, top, bottom, pushed, delivered, owner_b,
                   thief_pc, thief_t, thief_val>>

MatchOwnerPopResolve(ev) ==
    /\ ev.event = "OwnerPopResolve"
    /\ ev.actor = "owner"
    /\ owner_pc = "pop_resolve"
    /\ ev.b = owner_b
    /\ ev.t = owner_t
    /\ IF owner_t > owner_b
       THEN /\ ev.won = FALSE
            /\ ev.task = 0
            /\ bottom' = owner_b + 1
            /\ owner_pc' = "idle"
            /\ top' = top
            /\ UNCHANGED <<deque, pushed, delivered, owner_b, owner_t,
                           thief_pc, thief_t, thief_val>>
       ELSE IF owner_t < owner_b
            THEN /\ deque[owner_b] # 0
                 /\ ev.won = TRUE
                 /\ ev.task = deque[owner_b]
                 /\ delivered' = Append(delivered, <<deque[owner_b], "owner">>)
                 /\ deque' = [deque EXCEPT ![owner_b] = 0]
                 /\ owner_pc' = "idle"
                 /\ top' = top
                 /\ bottom' = bottom
                 /\ UNCHANGED <<pushed, owner_b, owner_t,
                                thief_pc, thief_t, thief_val>>
            ELSE /\ IF top = owner_t
                    THEN /\ deque[owner_b] # 0
                         /\ ev.won = TRUE
                         /\ ev.task = deque[owner_b]
                         /\ top' = top + 1
                         /\ delivered' = Append(delivered, <<deque[owner_b], "owner">>)
                         /\ deque' = [deque EXCEPT ![owner_b] = 0]
                    ELSE /\ ev.won = FALSE
                         /\ ev.task = 0
                         /\ UNCHANGED <<deque, top, delivered>>
                 /\ bottom' = owner_b + 1
                 /\ owner_pc' = "idle"
                 /\ UNCHANGED <<pushed, owner_b, owner_t,
                                thief_pc, thief_t, thief_val>>
    /\ top' = ev.top
    /\ bottom' = ev.bottom
    /\ l' = l + 1

MatchStealReadTop(ev) ==
    /\ ev.event = "StealReadTop"
    /\ ev.actor \in Thieves
    /\ LET tid == ev.actor IN
       /\ thief_pc[tid] = "idle"
       /\ ev.t = top
       /\ ev.won = FALSE
       /\ ev.task = 0
       /\ thief_t' = [thief_t EXCEPT ![tid] = top]
       /\ thief_pc' = [thief_pc EXCEPT ![tid] = "read_bottom"]
       /\ top = ev.top
       /\ bottom = ev.bottom
       /\ l' = l + 1
       /\ UNCHANGED <<deque, top, bottom, pushed, delivered,
                      owner_pc, owner_b, owner_t, thief_val>>

MatchStealReadBottom(ev) ==
    /\ ev.event = "StealReadBottom"
    /\ ev.actor \in Thieves
    /\ LET tid == ev.actor IN
       /\ thief_pc[tid] = "read_bottom"
       /\ ev.t = thief_t[tid]
       /\ ev.b = bottom
       /\ IF thief_t[tid] >= bottom
          THEN /\ ev.won = FALSE
               /\ ev.task = 0
               /\ thief_pc' = [thief_pc EXCEPT ![tid] = "idle"]
               /\ thief_val' = [thief_val EXCEPT ![tid] = 0]
          ELSE /\ ev.won = TRUE
               /\ IF deque[thief_t[tid]] # 0
                  THEN /\ ev.task = deque[thief_t[tid]]
                       /\ thief_val' = [thief_val EXCEPT ![tid] = deque[thief_t[tid]]]
                  ELSE /\ top > thief_t[tid]
                       /\ ev.task \in Tasks
                       /\ thief_val' = [thief_val EXCEPT ![tid] = 0]
               /\ thief_pc' = [thief_pc EXCEPT ![tid] = "try_cas"]
       /\ top = ev.top
       /\ bottom = ev.bottom
       /\ l' = l + 1
       /\ UNCHANGED <<deque, top, bottom, pushed, delivered,
                      owner_pc, owner_b, owner_t, thief_t>>

MatchStealCommit(ev) ==
    /\ ev.event = "StealCommit"
    /\ ev.actor \in Thieves
    /\ LET tid == ev.actor IN
       /\ thief_pc[tid] = "try_cas"
       /\ ev.t = thief_t[tid]
       /\ IF top = thief_t[tid]
          THEN /\ thief_val[tid] # 0
               /\ deque[thief_t[tid]] = thief_val[tid]
               /\ ev.won = TRUE
               /\ ev.task = thief_val[tid]
               /\ top' = top + 1
               /\ delivered' = Append(delivered, <<thief_val[tid], tid>>)
               /\ deque' = [deque EXCEPT ![thief_t[tid]] = 0]
          ELSE /\ ev.won = FALSE
               /\ ev.task = 0
               /\ UNCHANGED <<deque, top, delivered>>
       /\ thief_pc' = [thief_pc EXCEPT ![tid] = "idle"]
       /\ thief_val' = [thief_val EXCEPT ![tid] = 0]
       /\ top' = ev.top
       /\ bottom = ev.bottom
       /\ l' = l + 1
       /\ UNCHANGED <<bottom, pushed, owner_pc, owner_b, owner_t, thief_t>>

-----------------------------------------------------------------------------
TraceNext ==
    /\ l <= Len(Trace)
    /\ LET ev == Trace[l] IN
       \/ MatchPush(ev)
       \/ MatchOwnerPopDecBottom(ev)
       \/ MatchOwnerPopReadTop(ev)
       \/ MatchOwnerPopResolve(ev)
       \/ MatchStealReadTop(ev)
       \/ MatchStealReadBottom(ev)
       \/ MatchStealCommit(ev)

Done ==
    /\ l = Len(Trace) + 1
    /\ UNCHANGED trace_vars

Next == TraceNext \/ Done

Spec == TraceInit /\ [][Next]_trace_vars /\ WF_trace_vars(TraceNext)

-----------------------------------------------------------------------------
TypeOK ==
    /\ (owner_pc = "idle" => top <= bottom)
    /\ (owner_pc # "idle" => top <= bottom + 1)
    /\ bottom <= MaxSlot
    /\ pushed \subseteq Tasks
    /\ owner_pc \in {"idle", "pop_read_top", "pop_resolve"}
    /\ \A t \in Thieves : thief_pc[t] \in {"idle", "read_bottom", "try_cas"}
    /\ l \in 1..(Len(Trace) + 1)

UniqueHandover ==
    \A i, j \in 1..Len(delivered) :
        (i # j) => delivered[i][1] # delivered[j][1]

OnlyDeliveredPushed ==
    \A i \in 1..Len(delivered) : delivered[i][1] \in pushed

DeliveredSubset ==
    {delivered[i][1] : i \in 1..Len(delivered)} \subseteq pushed

TraceFullyMatched ==
    Len(Trace) > 0 /\ <>(l > Len(Trace))

=============================================================================
