------------------------------- MODULE FractalPingPong -------------------------------
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    MaxSpheres,
    BankCapacity

VARIABLES
    activeSpheres,
    activeBank,
    writeCount,
    readCount

vars == <<activeSpheres, activeBank, writeCount, readCount>>

-----------------------------------------------------------------------------
Init ==
    /\ activeSpheres = {1}
    /\ activeBank = [s \in 1..MaxSpheres |-> "A"]
    /\ writeCount = [s \in 1..MaxSpheres |-> 0]
    /\ readCount = [s \in 1..MaxSpheres |-> 0]

-----------------------------------------------------------------------------
Inflate ==
    /\ Cardinality(activeSpheres) < MaxSpheres
    /\ \E new_s \in (1..MaxSpheres) \ activeSpheres:
        /\ activeSpheres' = activeSpheres \cup {new_s}
        /\ activeBank' = [activeBank EXCEPT ![new_s] = "A"]
        /\ writeCount' = [writeCount EXCEPT ![new_s] = 0]
        /\ readCount' = [readCount EXCEPT ![new_s] = 0]

Deflate ==
    /\ \E s \in activeSpheres:
        /\ writeCount[s] = 0
        /\ readCount[s] = 0
        /\ activeSpheres' = activeSpheres \ {s}
        \* v2: savunmacı temizlik — sonraki Inflate'a gizli bağımlılık yok
        /\ activeBank' = [activeBank EXCEPT ![s] = "A"]
        /\ writeCount' = [writeCount EXCEPT ![s] = 0]
        /\ readCount' = [readCount EXCEPT ![s] = 0]

-----------------------------------------------------------------------------
WriteData(s) ==
    /\ s \in activeSpheres
    /\ writeCount[s] < BankCapacity
    /\ writeCount' = [writeCount EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<activeSpheres, activeBank, readCount>>

ReadData(s) ==
    /\ s \in activeSpheres
    /\ readCount[s] < writeCount[s]
    /\ readCount' = [readCount EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<activeSpheres, activeBank, writeCount>>

SafeFlip(s) ==
    /\ s \in activeSpheres
    /\ readCount[s] = writeCount[s]
    /\ activeBank' = [activeBank EXCEPT ![s] = IF @ = "A" THEN "B" ELSE "A"]
    /\ readCount' = [readCount EXCEPT ![s] = 0]
    /\ writeCount' = [writeCount EXCEPT ![s] = 0]
    /\ UNCHANGED activeSpheres

-----------------------------------------------------------------------------
Next ==
    \/ Inflate
    \/ Deflate
    \/ \E s \in activeSpheres : WriteData(s)
    \/ \E s \in activeSpheres : ReadData(s)
    \/ \E s \in activeSpheres : SafeFlip(s)

-----------------------------------------------------------------------------
Spec == Init /\ [][Next]_vars
        /\ \A s \in 1..MaxSpheres : WF_vars(SafeFlip(s))

-----------------------------------------------------------------------------
TypeOK ==
    /\ \A s \in 1..MaxSpheres : activeBank[s] \in {"A", "B"}

CapacityInvariant ==
    \A s \in activeSpheres :
        /\ writeCount[s] <= BankCapacity
        /\ readCount[s] <= BankCapacity

NoOverReadInvariant ==
    \A s \in activeSpheres :
        readCount[s] <= writeCount[s]

\* v2: inactive sphere'larda temiz durum (Deflate/Inflate sözleşmesinin
\* görünür hali — eski modelde gizli bağımlılıktı)
InactiveClean ==
    \A s \in (1..MaxSpheres) \ activeSpheres :
        /\ writeCount[s] = 0
        /\ readCount[s] = 0
        /\ activeBank[s] = "A"

=============================================================================
