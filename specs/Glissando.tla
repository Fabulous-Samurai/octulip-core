---------------------------- MODULE Glissando ----------------------------
EXTENDS Naturals, Integers

CONSTANTS
    Cycles,             \* V-Cycle sayisi (orn. 2)
    Layers,             \* Her dongudeki teleskop katmani (orn. 2-3 TLC icin)
    Sweeps,             \* Katman basina ortogonal tarama sayisi (orn. 2)
    Dim,                \* Problem boyutu D (orn. 2)
    LbfgsM,             \* Ring-buffer gecmis boyutu M (orn. 2-5)
    MidPolishSteps,     \* Ara dongu L-BFGS adim limiti
    FinalPolishSteps,   \* Son dongu L-BFGS adim limiti
    MaxLS,              \* Armijo backtracking maks. deneme (C++'ta 12)
    MaxEnergy           \* Soyutlanmis baslangic enerji ust siniri

ASSUME
    /\ Cycles \in Nat \ {0}
    /\ Layers \in Nat \ {0}
    /\ Sweeps \in Nat \ {0}
    /\ Dim \in Nat \ {0}
    /\ LbfgsM \in Nat \ {0}
    /\ MidPolishSteps \in Nat
    /\ FinalPolishSteps \in Nat
    /\ MaxLS \in Nat \ {0}
    /\ MaxEnergy \in Nat \ {0}

VARIABLES
    phase,          \* "Telescoping" | "Polish" | "Done"
    cycle,          \* 0 .. Cycles
    layer,          \* 0 .. Layers - 1
    sweep,          \* 0 .. Sweeps - 1
    ray,            \* 0 .. Dim
    improved,       \* BOOLEAN: mevcut taramada iyilesme oldu mu
    polish_step,    \* 0 .. FinalPolishSteps
    p_limit,        \* Mevcut Faz 3 adim ust siniri
    fx,             \* Mevcut en iyi enerji (soyut tamsayi)
    prev_fx,        \* Bir onceki adimin enerjisi
    head,           \* L-BFGS ring-buffer bas indeksi
    count,          \* L-BFGS ring-buffer aktif eleman sayisi
    nfev            \* Toplam amac fonksiyonu degerlendirme sayaci

vars == <<phase, cycle, layer, sweep, ray, improved,
          polish_step, p_limit, fx, prev_fx, head, count, nfev>>

\* Teorik en kotu durum degerlendirme ust siniri (kapali form)
MaxEvals ==
    1
    + (Cycles * Layers * Sweeps * Dim * 6)
    + (Cycles * 2 * Dim)
    + (((Cycles - 1) * MidPolishSteps + FinalPolishSteps) * (MaxLS + 2 * Dim))

---------------------------------------------------------------------------
\* BASLANGIC DURUMU
---------------------------------------------------------------------------
Init ==
    /\ phase = "Telescoping"
    /\ cycle = 0
    /\ layer = 0
    /\ sweep = 0
    /\ ray = 0
    /\ improved = FALSE
    /\ polish_step = 0
    /\ p_limit = 0
    /\ fx \in 0..MaxEnergy
    /\ prev_fx = fx
    /\ head = 0
    /\ count = 0
    /\ nfev = 1

---------------------------------------------------------------------------
\* FAZ 1 & 2: TOPOLOJIK TELESKOPLAMA (6-Noktali Altin Oran Isin Taramasi)
---------------------------------------------------------------------------
ProbeRay ==
    /\ phase = "Telescoping"
    /\ ray < Dim
    /\ prev_fx' = fx
    /\ \/ /\ fx > 0
          /\ \E new_e \in 0..(fx - 1) :
                /\ fx' = new_e
                /\ improved' = TRUE
       \/ /\ fx' = fx
          /\ improved' = improved
    /\ ray' = ray + 1
    /\ nfev' = nfev + 6
    /\ UNCHANGED <<phase, cycle, layer, sweep, polish_step, p_limit, head, count>>

FinishSweep ==
    /\ phase = "Telescoping"
    /\ ray = Dim
    /\ IF (sweep + 1 < Sweeps) /\ (improved \/ sweep = 0)
       THEN \* Ayni katmanda sonraki ortogonal cerceveye gec
            /\ sweep' = sweep + 1
            /\ ray' = 0
            /\ improved' = FALSE
            /\ UNCHANGED <<phase, cycle, layer, polish_step, p_limit,
                           fx, prev_fx, head, count, nfev>>
       ELSE IF layer + 1 < Layers
            THEN \* Bir alt olcege (delta * rho) in
                 /\ layer' = layer + 1
                 /\ sweep' = 0
                 /\ ray' = 0
                 /\ improved' = FALSE
                 /\ UNCHANGED <<phase, cycle, polish_step, p_limit,
                                fx, prev_fx, head, count, nfev>>
            ELSE \* Katmanlar bitti -> Faz 3 (L-BFGS Polish) baslat
                 /\ phase' = "Polish"
                 /\ polish_step' = 0
                 /\ p_limit' = IF cycle + 1 < Cycles
                               THEN MidPolishSteps
                               ELSE FinalPolishSteps
                 /\ head' = 0
                 /\ count' = 0
                 /\ nfev' = nfev + (2 * Dim)   \* Baslangic numeric_grad
                 /\ UNCHANGED <<cycle, layer, sweep, ray, improved, fx, prev_fx>>

---------------------------------------------------------------------------
\* FAZ 3: SIFIR-TAHSISLI RING-BUFFER TWO-LOOP L-BFGS + ARMIJO
---------------------------------------------------------------------------
\* Adim kabul edildi (Armijo saglandi); s^T*y > 0 ise ring-buffer guncellenir
PolishAccept ==
    /\ phase = "Polish"
    /\ polish_step < p_limit
    /\ fx > 0
    /\ \E new_e \in 0..(fx - 1) :
          /\ prev_fx' = fx
          /\ fx' = new_e
    /\ \/ \* Sekant kosulu saglandi -> Ring-buffer push
          IF count < LbfgsM
          THEN /\ count' = count + 1
               /\ head' = head
          ELSE /\ count' = count
               /\ head' = (head + 1) % LbfgsM
       \/ \* Sekant kosulu saglanmadi -> Hafiza degismez
          UNCHANGED <<head, count>>
    /\ polish_step' = polish_step + 1
    /\ nfev' = nfev + MaxLS + (2 * Dim)
    /\ UNCHANGED <<phase, cycle, layer, sweep, ray, improved, p_limit>>

\* Armijo tikanmasi: Hafiza doluysa sifirla ve iterasyonu ilerlet (livelock yok)
PolishResetOnStall ==
    /\ phase = "Polish"
    /\ polish_step < p_limit
    /\ count > 0
    /\ head' = 0
    /\ count' = 0
    /\ prev_fx' = fx
    /\ polish_step' = polish_step + 1
    /\ nfev' = nfev + MaxLS
    /\ UNCHANGED <<phase, cycle, layer, sweep, ray, improved, p_limit, fx>>

\* Faz 3 cikisi (limit doldu, gradyan < tol veya hafizasiz tikanma)
PolishExit ==
    /\ phase = "Polish"
    /\ (polish_step = p_limit \/ fx = 0 \/ count = 0)
    /\ nfev' = IF polish_step < p_limit THEN nfev + MaxLS ELSE nfev
    /\ prev_fx' = fx
    /\ head' = 0
    /\ count' = 0
    /\ polish_step' = 0
    /\ p_limit' = 0
    /\ IF cycle + 1 < Cycles
       THEN \* Sonraki V-Cycle'a gec
            /\ phase' = "Telescoping"
            /\ cycle' = cycle + 1
            /\ layer' = 0
            /\ sweep' = 0
            /\ ray' = 0
            /\ improved' = FALSE
            /\ UNCHANGED <<fx>>
       ELSE \* Tum donguler tamamlandi
            /\ phase' = "Done"
            /\ cycle' = Cycles
            /\ UNCHANGED <<layer, sweep, ray, improved, fx>>

\* Sonlanmis durumda deadlock yerine zararsiz bekleme (stuttering)
Terminated ==
    /\ phase = "Done"
    /\ UNCHANGED vars

Next ==
    \/ ProbeRay
    \/ FinishSweep
    \/ PolishAccept
    \/ PolishResetOnStall
    \/ PolishExit
    \/ Terminated

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

---------------------------------------------------------------------------
\* SAFETY (GUVENLIK) INVARYANTLARI
---------------------------------------------------------------------------
TypeOK ==
    /\ phase \in {"Telescoping", "Polish", "Done"}
    /\ cycle \in 0..Cycles
    /\ layer \in 0..(Layers - 1)
    /\ sweep \in 0..(Sweeps - 1)
    /\ ray \in 0..Dim
    /\ improved \in BOOLEAN
    /\ polish_step \in 0..FinalPolishSteps
    /\ p_limit \in 0..FinalPolishSteps
    /\ fx \in 0..MaxEnergy
    /\ prev_fx \in 0..MaxEnergy
    /\ head \in 0..(LbfgsM - 1)
    /\ count \in 0..LbfgsM
    /\ nfev \in Nat

RingBufferSafety ==
    /\ count <= LbfgsM
    /\ head >= 0
    /\ head < LbfgsM

MonotonicState ==
    fx <= prev_fx

EvalBudgetSafety ==
    nfev <= MaxEvals

---------------------------------------------------------------------------
\* TEMPORAL OZELLIKLER (MONOTONLUK & SONLANMA)
---------------------------------------------------------------------------
MonotonicDescent ==
    [][fx' <= fx]_vars

Termination ==
    <>(phase = "Done")

===========================================================================
