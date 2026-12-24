------------------------------- MODULE ChaseLevDeque -------------------------------
EXTENDS Naturals, Sequences, FiniteSets

\* ============================================================================
\* Chase-Lev Work-Stealing Deque — DOĞRU MODEL (r3)
\*
\* r3 FIX: Push artık HER görevi yalnızca BİR KEZ üretebilir (pushed kümesi).
\* Gerçek sistemde task_id benzersizdir; eski modelde aynı task'in kopyaları
\* meşru itilebiliyordu ve UniqueHandover'ı gereksiz ihlal ediyordu.
\* Benzersizlik modeldeyken UniqueHandover gerçek sözleşmeye dönüşür:
\* "dağıtılan her görev tam bir kez, tek tüketiciye."
\* ============================================================================

CONSTANTS
    Owner,
    Thieves,
    Tasks

VARIABLES
    deque,
    top,
    bottom,
    pushed,      \* r3: yayımlanmış görevler — benzersizlik kaynağı
    delivered

vars == <<deque, top, bottom, pushed, delivered>>

Init ==
    /\ deque = [i \in 0..20 |-> "EMPTY"]
    /\ top = 0
    /\ bottom = 0
    /\ pushed = {}
    /\ delivered = <<>>

-----------------------------------------------------------------------------
Push(task) ==
    /\ task \in Tasks
    /\ task \notin pushed          \* r3: her görev yalnızca BİR kez üretilir
    /\ bottom < 20
    /\ deque' = [deque EXCEPT ![bottom] = task]
    /\ bottom' = bottom + 1
    /\ pushed' = pushed \cup {task}
    /\ UNCHANGED <<top, delivered>>

OwnerPop ==
    /\ bottom > top
    /\ LET b == bottom - 1 IN
       IF top = b
       THEN \* Son eleman yarışı: owner YA DA bir thief kazanır — asla ikisi
            \/ /\ deque' = [deque EXCEPT ![b] = "EMPTY"]
               /\ top' = top + 1
               /\ bottom' = b + 1
               /\ delivered' = Append(delivered, <<deque[b], "owner">>)
               /\ pushed' = pushed
            \/ \E t \in Thieves :
               /\ deque' = [deque EXCEPT ![b] = "EMPTY"]
               /\ top' = top + 1
               /\ bottom' = b + 1
               /\ delivered' = Append(delivered, <<deque[b], t>>)
               /\ pushed' = pushed
       ELSE \* Birden fazla eleman — owner garantili kazanır
            /\ deque' = [deque EXCEPT ![b] = "EMPTY"]
            /\ bottom' = b
            /\ delivered' = Append(delivered, <<deque[b], "owner">>)
            /\ UNCHANGED <<top, pushed>>

Steal(t) ==
    /\ t \in Thieves
    /\ top < bottom
    /\ deque' = [deque EXCEPT ![top] = "EMPTY"]
    /\ top' = top + 1
    /\ delivered' = Append(delivered, <<deque[top], t>>)
    /\ UNCHANGED <<bottom, pushed>>

-----------------------------------------------------------------------------
Next ==
    \/ \E task \in Tasks : Push(task)
    \/ OwnerPop
    \/ \E t \in Thieves : Steal(t)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ top <= bottom
    /\ bottom <= 20
    /\ pushed \subseteq Tasks

\* SÖZLEŞMENİN ÖZÜ: her görev (push kümesinde benzersiz olan) TAM BİR kez
\* ve TEK bir tüketiciciye teslim edilir. Fantom-bottom bug'ı bunu ihlal etti.
UniqueHandover ==
    \A i, j \in 1..Len(delivered) :
        (i # j) => delivered[i][1] # delivered[j][1]

OnlyDeliveredPushed ==
    \A i \in 1..Len(delivered) : delivered[i][1] \in pushed

\* r3: teslim edilen küme = pushed kümesi (tüm görevler en son dağıtılır —
\* terminal durumda; ara durumda delivered <= pushed)
DeliveredSubset ==
    {delivered[i][1] : i \in 1..Len(delivered)} \subseteq pushed

=============================================================================
