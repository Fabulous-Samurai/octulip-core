------------------------------- MODULE ChaseLevBuggy -------------------------------
EXTENDS Naturals, Sequences, FiniteSets

\* ============================================================================
\* Chase-Lev BUGLI MODEL (r4b) — SAYAÇ SOYUTLAMASI
\*
\* Fantom-bottom'un özü: thief CAS kazanınca owner'ın bottom'ı İLERİ
\* atlar (fantom region) ve o region'daki slotlar DEĞERLİ sayılır —
\* stale görev dağıtılır. Sayaç modeli: distributed > pushed MÜMKÜNDÜR
\* (aynı görev iki kez dağıtılır). Doğru algoritmada asla değildir.
\*
\* İNVARİANT: distributed <= pushed  ← BUGLI modelde İHLAL EDİLİR.
\* ============================================================================

CONSTANTS
    MaxTasks

VARIABLES
    pushed,       \* yayımlanan görev sayısı (push başına +1)
    distributed,  \* dağıtılan görev sayısı (pop/steal başına +1)
    phantom       \* fantom region açık mı (CAS-kayıp sonrası TRUE)

vars == <<pushed, distributed, phantom>>

Init ==
    /\ pushed = 0
    /\ distributed = 0
    /\ phantom = FALSE

-----------------------------------------------------------------------------
Push ==
    /\ pushed < MaxTasks
    /\ pushed' = pushed + 1
    /\ UNCHANGED <<distributed, phantom>>

\* Owner normal pop (yarışı kazanmış ya da son-eleman olmayan)
PopNormal ==
    /\ distributed < pushed
    /\ distributed' = distributed + 1
    /\ UNCHANGED <<pushed, phantom>>

\* Owner son-eleman yarışında CAS KAYBEDER → thief kazandı, owner FANTOM
\* bottom yazdı. Fantom region: atlayan bottom, STALE görevi meşru gösterir.
\* (Bilinçli olarak koşulsuz: adversarial çevre her an yarış kaybedebilir —
\*  gerçek sistemde bu olasılıktır, kesinlik değil.)
OwnerCasLost_Phantom ==
    /\ phantom' = TRUE
    /\ UNCHANGED <<pushed, distributed>>

\* Fantom region'dayken dağıtım push HARCAMADAN olur (stale değer dağıtılır)
\* → distributed > pushed anı = UniqueHandover ihlali.
StealFromPhantom ==
    /\ phantom
    /\ distributed' = distributed + 1
    /\ phantom' = FALSE          \* fantom tek kez dağıtılır
    /\ UNCHANGED pushed

-----------------------------------------------------------------------------
Next ==
    \/ Push
    \/ PopNormal
    \/ OwnerCasLost_Phantom
    \/ StealFromPhantom

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* BUGLI modelde İHLAL: distributed > pushed anı (aynı görev iki kez
\* dağıtılmış demektir — gerçek UniqueHandover sözleşmesinin kesin
\* sayısal soyutlaması).
UniqueHandover ==
    distributed <= pushed

=============================================================================
