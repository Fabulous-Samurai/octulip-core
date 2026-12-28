----------------------- MODULE OctulipSupervisor -----------------------
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Pools,       \* {0, 1}
    MaxEpoch     \* 4

VARIABLES
    feed_epoch,
    grain_epoch,
    harvest_epoch,
    bank_owner,
    lagrange_reader

vars == <<feed_epoch, grain_epoch, harvest_epoch, bank_owner, lagrange_reader>>

BankOf(epoch) == epoch % 3

Init ==
    /\ feed_epoch     = [p \in Pools |-> 0]
    /\ grain_epoch    = [p \in Pools |-> 0]
    /\ harvest_epoch  = [p \in Pools |-> 0]
    /\ bank_owner     = [p \in Pools |-> [b \in 0..2 |-> "None"]]
    /\ lagrange_reader= [p \in Pools |-> FALSE]

-----------------------------------------------------------------------------
\* 1. Feed: Sadece o anki bank boşsa (None) yazabilir
Feed(p) ==
    /\ feed_epoch[p] - harvest_epoch[p] < 2
    /\ feed_epoch[p] < MaxEpoch
    /\ LET b == BankOf(feed_epoch[p]) IN
       /\ bank_owner[p][b] = "None"
       /\ bank_owner' = [bank_owner EXCEPT ![p][b] = "Feed"]
       /\ feed_epoch' = [feed_epoch EXCEPT ![p] = @ + 1]
       /\ UNCHANGED <<grain_epoch, harvest_epoch, lagrange_reader>>

\* 2. Grain: Feed'in bitirdiği paketi alır
Grain(p) ==
    /\ grain_epoch[p] < feed_epoch[p]
    /\ LET b == BankOf(grain_epoch[p]) IN
       /\ bank_owner[p][b] = "Feed"
       /\ bank_owner' = [bank_owner EXCEPT ![p][b] = "Grain"]
       /\ grain_epoch' = [grain_epoch EXCEPT ![p] = @ + 1]
       /\ UNCHANGED <<feed_epoch, harvest_epoch, lagrange_reader>>

\* 3. Harvest: Grain'in bitirdiği paketi alır
Harvest(p) ==
    /\ harvest_epoch[p] < grain_epoch[p]
    /\ LET b == BankOf(harvest_epoch[p]) IN
       /\ bank_owner[p][b] = "Grain"
       /\ bank_owner' = [bank_owner EXCEPT ![p][b] = "Harvest"]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, lagrange_reader>>

\* 4. Harvest Bitişi (Release): FIFO sırasıyla serbest bırakılır; okuyucu
\*    bitmeden bank asla serbest kalmaz (Lagrange köprü sözleşmesi)
HarvestRelease(p) ==
    /\ harvest_epoch[p] < grain_epoch[p]
    /\ LET b == BankOf(harvest_epoch[p]) IN
       /\ bank_owner[p][b] = "Harvest"
       /\ ~lagrange_reader[p]
       /\ bank_owner' = [bank_owner EXCEPT ![p][b] = "None"]
       /\ harvest_epoch' = [harvest_epoch EXCEPT ![p] = @ + 1]
       /\ UNCHANGED <<feed_epoch, grain_epoch, lagrange_reader>>

\* 5. Lagrange Bridge
LagrangeBridgeAcquire(p) ==
    /\ LET b == BankOf(harvest_epoch[p]) IN
       /\ bank_owner[p][b] = "Harvest"
       /\ ~lagrange_reader[p]
       /\ lagrange_reader' = [lagrange_reader EXCEPT ![p] = TRUE]
       /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, bank_owner>>

LagrangeBridgeRelease(p) ==
    /\ lagrange_reader[p]
    /\ lagrange_reader' = [lagrange_reader EXCEPT ![p] = FALSE]
    /\ UNCHANGED <<feed_epoch, grain_epoch, harvest_epoch, bank_owner>>

Next ==
    \E p \in Pools :
        \/ Feed(p)
        \/ Grain(p)
        \/ Harvest(p)
        \/ HarvestRelease(p)
        \/ LagrangeBridgeAcquire(p)
        \/ LagrangeBridgeRelease(p)

-----------------------------------------------------------------------------
\* DEĞİŞMEZLER (INVARIANTS)

\* v2: tip güvenliği — state makinesinin geçerli değer alanlarını bağlar
TypeOK ==
    /\ \A p \in Pools :
        /\ feed_epoch[p] \in 0..MaxEpoch
        /\ grain_epoch[p] \in 0..MaxEpoch
        /\ harvest_epoch[p] \in 0..MaxEpoch
        /\ \A b \in 0..2 : bank_owner[p][b] \in {"None","Feed","Grain","Harvest"}

OrderInvariant ==
    \A p \in Pools :
        /\ feed_epoch[p] >= grain_epoch[p]
        /\ grain_epoch[p] >= harvest_epoch[p]

\* v2 ESKI: "~(Feed /\ Grain)" her zaman TRUE'ydu (tek değer alanı) — hicbir
\* sey yakalamazdi. GÜÇLÜ VERSIYON: her bankin sahibi, fazin izin verdigi
\* kumede OLMALI. Feed'in Grain/Harvest'li bankaya yazma denemesini yakalar:
PhaseValid ==
    \A p \in Pools :
        /\ bank_owner[p][BankOf(feed_epoch[p])]    \in {"None", "Feed"}
        /\ bank_owner[p][BankOf(grain_epoch[p])]   \in {"None", "Feed", "Grain"}
        /\ bank_owner[p][BankOf(harvest_epoch[p])] \in {"None", "Feed", "Grain", "Harvest"}

\* Eski adıyla NoDataRaceInvariant — geriye uyumluluk icin korundu:
\* Aktif Feed ve Harvest banklarinin ayrik olmasini ve okuyucu dondurmasini denetler:
NoDataRaceInvariant ==
    \A p \in Pools :
        /\ (feed_epoch[p] > harvest_epoch[p] =>
                BankOf(feed_epoch[p]) /= BankOf(harvest_epoch[p]))
        /\ (lagrange_reader[p] =>
                bank_owner[p][BankOf(harvest_epoch[p])] = "Harvest")
        /\ PhaseValid

BackpressureInvariant ==
    \A p \in Pools :
        feed_epoch[p] - harvest_epoch[p] <= 2

LagrangeSafetyInvariant ==
    \A p \in Pools :
        lagrange_reader[p] =>
        (\E b \in 0..2 : bank_owner[p][b] = "Harvest")

\* v2: okur aktifken bank sahibi degisemez — Lagrange sozlesmesinin keskin
\* hali (eski LagrangeSafety'nin zayif kalan durumunu kapatir):
ReaderFreezesBank ==
    \A p \in Pools :
        lagrange_reader[p] =>
            bank_owner[p][BankOf(harvest_epoch[p])] = "Harvest"

Spec == Init /\ [][Next]_vars

=============================================================================
