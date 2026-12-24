------------------------ MODULE AtomicOrbitModel_Full ------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Spheres \* Örn: {1, 2, 3} (hızlı TLC liveness kanıtı için)

VARIABLES
    centerHealth,  \* [Spheres -> {"Healthy", "Poisoned"}]
    sphereState,   \* [Spheres -> {"Active", "Defending", "Isolated", "Mitosis"}]
    petalOwner,    \* [Spheres -> Spheres] (biyektif sahiplik haritası)
    fsmState,      \* [Spheres -> {"Idle","Feed","FeedReady","Grain","GrainReady","Harvest","Fault"}]
    poisonBudget   \* Sonlu zehirleme bütçesi (kararlı durum analizi için)

vars == <<centerHealth, sphereState, petalOwner, fsmState, poisonBudget>>

FsmStates == {"Idle", "Feed", "FeedReady", "Grain", "GrainReady", "Harvest", "Fault"}

TypeOK ==
    /\ centerHealth \in [Spheres -> {"Healthy", "Poisoned"}]
    /\ sphereState  \in [Spheres -> {"Active", "Defending", "Isolated", "Mitosis"}]
    /\ petalOwner   \in [Spheres -> Spheres]
    /\ fsmState     \in [Spheres -> FsmStates]
    /\ poisonBudget \in 0..2

Init ==
    /\ centerHealth = [s \in Spheres |-> "Healthy"]
    /\ sphereState  = [s \in Spheres |-> "Active"]
    /\ petalOwner   = [s \in Spheres |-> s]
    /\ fsmState     = [s \in Spheres |-> "Idle"]
    /\ poisonBudget = 2

\* --- 7-Durumlu Atomik FSM ve O(1) Havuzlar Arası Petal Takası ---
StepFSM(s) ==
    /\ sphereState[s] = "Active"
    /\ centerHealth[s] = "Healthy"
    /\ fsmState' = [fsmState EXCEPT ![s] =
            IF @ = "Idle"       THEN "Feed"
            ELSE IF @ = "Feed"       THEN "FeedReady"
            ELSE IF @ = "FeedReady"  THEN "Grain"
            ELSE IF @ = "Grain"      THEN "GrainReady"
            ELSE IF @ = "GrainReady" THEN "Harvest"
            ELSE "Idle"]
    /\ UNCHANGED <<centerHealth, sphereState, petalOwner, poisonBudget>>

\* O(1) kilit-serbest pointer-swap: iki sağlıklı havuz petal sahipliğini takas eder
SwapPetals(p, q) ==
    /\ p /= q
    /\ sphereState[p] = "Active" /\ sphereState[q] = "Active"
    /\ fsmState[p] = "FeedReady" /\ fsmState[q] = "Idle"
    /\ petalOwner' = [petalOwner EXCEPT ![p] = petalOwner[q], ![q] = petalOwner[p]]
    /\ fsmState'   = [fsmState   EXCEPT ![p] = "Idle", ![q] = "Grain"]
    /\ UNCHANGED <<centerHealth, sphereState, poisonBudget>>

\* --- SentinelTCell Anomali İzolasyonu & Mitosis Protokolü ---
InjectPoison(s) ==
    /\ poisonBudget > 0
    /\ centerHealth[s] = "Healthy"
    /\ sphereState[s]  = "Active"
    /\ centerHealth' = [centerHealth EXCEPT ![s] = "Poisoned"]
    /\ fsmState'     = [fsmState     EXCEPT ![s] = "Fault"]
    /\ poisonBudget' = poisonBudget - 1
    /\ UNCHANGED <<sphereState, petalOwner>>

DetectAndDefend(s) ==
    /\ centerHealth[s] = "Poisoned"
    /\ sphereState[s]  = "Active"
    /\ sphereState' = [sphereState EXCEPT ![s] = "Defending"]
    /\ UNCHANGED <<centerHealth, petalOwner, fsmState, poisonBudget>>

IsolateSphere(s) ==
    /\ centerHealth[s] = "Poisoned"
    /\ sphereState[s]  = "Defending"
    /\ sphereState' = [sphereState EXCEPT ![s] = "Isolated"]
    /\ UNCHANGED <<centerHealth, petalOwner, fsmState, poisonBudget>>

StartMitosis(s) ==
    /\ centerHealth[s] = "Poisoned"
    /\ sphereState[s]  = "Isolated"
    /\ sphereState' = [sphereState EXCEPT ![s] = "Mitosis"]
    /\ UNCHANGED <<centerHealth, petalOwner, fsmState, poisonBudget>>

CompleteMitosis(s) ==
    /\ sphereState[s] = "Mitosis"
    /\ centerHealth' = [centerHealth EXCEPT ![s] = "Healthy"]
    /\ sphereState'  = [sphereState  EXCEPT ![s] = "Active"]
    /\ fsmState'     = [fsmState     EXCEPT ![s] = "Idle"]
    /\ UNCHANGED <<petalOwner, poisonBudget>>

Next ==
    \/ \E s \in Spheres :
        \/ StepFSM(s)
        \/ InjectPoison(s)
        \/ DetectAndDefend(s)
        \/ IsolateSphere(s)
        \/ StartMitosis(s)
        \/ CompleteMitosis(s)
    \/ \E p, q \in Spheres : SwapPetals(p, q)

Fairness ==
    \A s \in Spheres :
        /\ WF_vars(DetectAndDefend(s))
        /\ WF_vars(IsolateSphere(s))
        /\ WF_vars(StartMitosis(s))
        /\ WF_vars(CompleteMitosis(s))

Spec == Init /\ [][Next]_vars /\ Fairness

\* ================= SAFETY INVARIANTS =================
UniquePetalOwnership ==
    \A p, q \in Spheres : (p /= q) => (petalOwner[p] /= petalOwner[q])

NoBlindIsolation ==
    \A s \in Spheres : (sphereState[s] = "Isolated") => (centerHealth[s] = "Poisoned")

\* ================= LIVENESS PROPERTY =================
MitosisCleansPoison ==
    \A s \in Spheres :
        (centerHealth[s] = "Poisoned") ~>
            (centerHealth[s] = "Healthy" /\ sphereState[s] = "Active")

=============================================================================
