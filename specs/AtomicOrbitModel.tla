------------------------------- MODULE AtomicOrbitModel -------------------------------
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Spheres,
    TulipCenters

VARIABLES
    sphereState,
    tcellState,
    centerHealth,
    tcellConnections

vars == <<sphereState, tcellState, centerHealth, tcellConnections>>

-----------------------------------------------------------------------------
Init ==
    /\ sphereState = [s \in Spheres |-> "Orbiting"]
    /\ tcellState = [s \in Spheres |-> "Patrolling"]
    /\ centerHealth = [s \in Spheres, c \in TulipCenters |-> "Clean"]
    /\ tcellConnections = [s \in Spheres |-> {}]

-----------------------------------------------------------------------------
ExtendTentacles(s) ==
    /\ sphereState[s] = "Orbiting"
    /\ tcellState[s] = "Patrolling"
    /\ tcellConnections' = [tcellConnections EXCEPT ![s] = TulipCenters]
    /\ tcellState' = [tcellState EXCEPT ![s] = "Scanning"]
    /\ UNCHANGED <<sphereState, centerHealth>>

ScanCenters(s) ==
    /\ tcellState[s] = "Scanning"
    /\ tcellConnections[s] = TulipCenters
    /\ IF \E c \in TulipCenters : centerHealth[<<s, c>>] = "Poisoned"
       THEN /\ tcellState' = [tcellState EXCEPT ![s] = "Defending"]
            /\ tcellConnections' = [tcellConnections EXCEPT ![s] = {}]
       ELSE /\ tcellState' = [tcellState EXCEPT ![s] = "Patrolling"]
            /\ tcellConnections' = [tcellConnections EXCEPT ![s] = {}]
    /\ UNCHANGED <<sphereState, centerHealth>>

DefendSphere(s) ==
    /\ tcellState[s] = "Defending"
    /\ sphereState' = [sphereState EXCEPT ![s] = "Isolated"]
    /\ tcellState' = [tcellState EXCEPT ![s] = "Patrolling"]
    /\ tcellConnections' = [tcellConnections EXCEPT ![s] = {}]
    /\ UNCHANGED centerHealth

Mitosis(s) ==
    /\ sphereState[s] = "Isolated"
    /\ sphereState' = [sphereState EXCEPT ![s] = "Orbiting"]
    \* Tüm merkezleri temizleyen doğru fonksiyon güncellemesi:
    /\ centerHealth' = [x \in Spheres \X TulipCenters |->
                          IF x[1] = s THEN "Clean" ELSE centerHealth[x]]
    /\ UNCHANGED <<tcellState, tcellConnections>>

PoisonCenter(s, c) ==
    \* v2: Isolated'ken de sızma denenebilir — gerçek tehdit modeli, zehri
    \* her fazda enjekte edebilir; Mitosis yine de temizler (savunma derinliği).
    /\ sphereState[s] \in {"Orbiting", "Isolated"}
    /\ centerHealth[<<s, c>>] = "Clean"
    /\ centerHealth' = [centerHealth EXCEPT ![<<s, c>>] = "Poisoned"]
    /\ UNCHANGED <<sphereState, tcellState, tcellConnections>>

-----------------------------------------------------------------------------
Next ==
    \/ \E s \in Spheres : ExtendTentacles(s)
    \/ \E s \in Spheres : ScanCenters(s)
    \/ \E s \in Spheres : DefendSphere(s)
    \/ \E s \in Spheres : Mitosis(s)
    \/ \E s \in Spheres, c \in TulipCenters : PoisonCenter(s, c)

-----------------------------------------------------------------------------
Spec == Init /\ [][Next]_vars
        /\ \A s \in Spheres : WF_vars(ScanCenters(s)) /\ WF_vars(Mitosis(s))

-----------------------------------------------------------------------------
TypeOK ==
    /\ \A s \in Spheres : sphereState[s] \in {"Orbiting", "Isolated"}
    /\ \A s \in Spheres : tcellState[s] \in {"Patrolling", "Scanning", "Defending"}

NoBlindIsolation ==
    \A s \in Spheres :
        sphereState[s] = "Isolated" =>
            \E c \in TulipCenters : centerHealth[<<s, c>>] = "Poisoned"

StrictScanning ==
    \A s \in Spheres :
        tcellState[s] = "Scanning" => tcellConnections[s] = TulipCenters

\* v2: Isolated sphere'a girilen zehir, Mitosis sonrası temizlenmiş olmalı
MitosisCleansPoison ==
    \A s \in Spheres :
        sphereState[s] = "Isolated" ~>
        \A c \in TulipCenters : centerHealth[<<s, c>>] = "Clean"

=============================================================================
