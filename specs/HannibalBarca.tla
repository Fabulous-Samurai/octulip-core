------------------------------- MODULE HannibalBarca -------------------------------
EXTENDS Naturals, Sequences, FiniteSets

\* ============================================================================
\* r3 FIX: processedCount sınırsız sayaçtı -> state space patladı (61M+).
\* MaxProcessed üst sınırı eklendi; sayacı dolduktan sonra sadece
\* Poison/Mitosis döngüsü kalır (terminal benzeri rejim).
\* ============================================================================

CONSTANTS
    Workers,
    Sentinels,
    MaxProcessed

VARIABLES
    cellState,
    ionBonds,
    decoyMode,
    processedCount

vars == <<cellState, ionBonds, decoyMode, processedCount>>

-----------------------------------------------------------------------------
Init ==
    /\ cellState = [w \in Workers |-> "Healthy"]
    /\ ionBonds = [w \in Workers |-> TRUE]
    /\ decoyMode = [w \in Workers |-> FALSE]
    /\ processedCount = 0

-----------------------------------------------------------------------------
ProcessData(w) ==
    /\ cellState[w] = "Healthy"
    /\ ionBonds[w] = TRUE
    /\ processedCount < MaxProcessed      \* r3: state-space tavanı
    /\ processedCount' = processedCount + 1
    /\ UNCHANGED <<cellState, ionBonds, decoyMode>>

PoisonAndIsolate(w) ==
    /\ cellState[w] = "Healthy"
    /\ ionBonds[w] = TRUE
    /\ cellState' = [cellState EXCEPT ![w] = "Isolated"]
    /\ ionBonds' = [ionBonds EXCEPT ![w] = FALSE]
    /\ decoyMode' = [decoyMode EXCEPT ![w] = TRUE]
    /\ UNCHANGED processedCount

RunDecoy(w, sn) ==
    /\ cellState[w] = "Isolated"
    /\ decoyMode[w] = TRUE
    /\ UNCHANGED vars                     \* izole: iş göremez, saldırı emilir

Mitosis(w) ==
    /\ cellState[w] = "Isolated"
    /\ decoyMode' = [decoyMode EXCEPT ![w] = FALSE]
    /\ ionBonds' = [ionBonds EXCEPT ![w] = TRUE]
    /\ cellState' = [cellState EXCEPT ![w] = "Healthy"]
    /\ UNCHANGED processedCount

-----------------------------------------------------------------------------
Next ==
    \/ \E w \in Workers : ProcessData(w)
    \/ \E w \in Workers : PoisonAndIsolate(w)
    \/ \E w \in Workers, sn \in Sentinels : RunDecoy(w, sn)
    \/ \E w \in Workers : Mitosis(w)

-----------------------------------------------------------------------------
Spec == Init /\ [][Next]_vars
        /\ \A w \in Workers : WF_vars(Mitosis(w))

-----------------------------------------------------------------------------
TypeOK ==
    /\ \A w \in Workers : cellState[w] \in {"Healthy", "Isolated"}
    /\ processedCount <= MaxProcessed

IsolationInvariant ==
    \A w \in Workers :
        cellState[w] = "Isolated" => ionBonds[w] = FALSE

DecoyIsolationInvariant ==
    \A w \in Workers :
        decoyMode[w] = TRUE => cellState[w] = "Isolated"

NoWorkWhileIsolated ==
    \A w \in Workers :
        cellState[w] = "Isolated" <=> (ionBonds[w] = FALSE /\ decoyMode[w] = TRUE)

EventuallyHeals ==
    \A w \in Workers :
        (cellState[w] = "Isolated") ~> (cellState[w] = "Healthy")

=============================================================================
