--------------------------- MODULE OctulipProtocol ---------------------------
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    NumPools,
    MaxSequence,
    WindowSize

VARIABLES
    pool_packets,
    slots,
    inflight_rx,
    pending_cas,
    expected_seq,
    delivered_seqs

vars == <<pool_packets, slots, inflight_rx, pending_cas, expected_seq, delivered_seqs>>

Pools == 0..(NumPools - 1)
Sequences == 1..MaxSequence
SlotIndices == 0..(WindowSize - 1)

SlotIdx(seq) == seq % WindowSize

InLinearWindow(seq, exp) ==
    /\ exp <= MaxSequence
    /\ seq <= MaxSequence
    /\ seq >= exp
    /\ seq < exp + WindowSize

-----------------------------------------------------------------------------
Init ==
    /\ pool_packets \in [Pools -> SUBSET Sequences]
    /\ \A s \in Sequences : \E p \in Pools : s \in pool_packets[p]
    /\ \A p1, p2 \in Pools : (p1 # p2) => (pool_packets[p1] \cap pool_packets[p2] = {})
    /\ slots = [i \in SlotIndices |-> [state |-> "Empty", seq |-> 0]]
    /\ inflight_rx = [i \in SlotIndices |-> 0]
    /\ pending_cas = {}
    /\ expected_seq = 1
    /\ delivered_seqs = <<>>

-----------------------------------------------------------------------------
\* Pre-CAS window check (models race between pre-CAS window check and slot CAS)
PreCheckWindow(p, seq) ==
    /\ seq \in pool_packets[p]
    /\ InLinearWindow(seq, expected_seq)
    /\ seq \notin pending_cas
    /\ pending_cas' = pending_cas \cup {seq}
    /\ UNCHANGED <<pool_packets, slots, inflight_rx, expected_seq, delivered_seqs>>

\* 1a. BeginReceive: CAS Empty -> Writing (either direct or delayed from PreCheckWindow)
BeginReceive(p, seq) ==
    /\ LET idx == SlotIdx(seq) IN
       /\ slots[idx].state = "Empty"
       /\ \/ /\ seq \in pool_packets[p]
             /\ InLinearWindow(seq, expected_seq)
             /\ pool_packets' = [pool_packets EXCEPT ![p] = @ \ {seq}]
             /\ pending_cas' = pending_cas
          \/ /\ seq \in pending_cas
             /\ pending_cas' = pending_cas \ {seq}
             /\ pool_packets' = pool_packets
       /\ slots' = [slots EXCEPT ![idx] = [state |-> "Writing", seq |-> 0]]
       /\ inflight_rx' = [inflight_rx EXCEPT ![idx] = seq]
       /\ UNCHANGED <<expected_seq, delivered_seqs>>

\* 1b. CompleteReceive: post-CAS recheck succeeds -> publish Ready
CompleteReceive(idx) ==
    /\ idx \in SlotIndices
    /\ slots[idx].state = "Writing"
    /\ LET seq == inflight_rx[idx] IN
       /\ seq \in Sequences
       /\ InLinearWindow(seq, expected_seq)
       /\ slots' = [slots EXCEPT ![idx] = [state |-> "Ready", seq |-> seq]]
       /\ inflight_rx' = [inflight_rx EXCEPT ![idx] = 0]
       /\ pool_packets' = [p \in Pools |-> pool_packets[p] \ {seq}]
       /\ UNCHANGED <<pending_cas, expected_seq, delivered_seqs>>

\* 1c. AbortStaleReceive: post-CAS recheck fails -> release slot back to Empty
AbortStaleReceive(idx) ==
    /\ idx \in SlotIndices
    /\ slots[idx].state = "Writing"
    /\ LET seq == inflight_rx[idx] IN
       /\ ~InLinearWindow(seq, expected_seq)
       /\ slots' = [slots EXCEPT ![idx] = [state |-> "Empty", seq |-> 0]]
       /\ inflight_rx' = [inflight_rx EXCEPT ![idx] = 0]
       /\ UNCHANGED <<pool_packets, pending_cas, expected_seq, delivered_seqs>>

-----------------------------------------------------------------------------
\* 2a. BeginCommit: CAS Ready -> Reading
BeginCommit ==
    /\ expected_seq <= MaxSequence
    /\ LET idx == SlotIdx(expected_seq) IN
       /\ slots[idx].state = "Ready"
       /\ slots' = [slots EXCEPT ![idx] = [state |-> "Reading", seq |-> @.seq]]
       /\ UNCHANGED <<pool_packets, inflight_rx, pending_cas, expected_seq, delivered_seqs>>

\* 2b. CompleteCommit: slot_seq == expected_seq -> deliver, advance expected_seq (saturates at MaxSequence + 1), wipe Empty
CompleteCommit ==
    /\ expected_seq <= MaxSequence
    /\ LET idx == SlotIdx(expected_seq) IN
       /\ slots[idx].state = "Reading"
       /\ slots[idx].seq = expected_seq
       /\ delivered_seqs' = Append(delivered_seqs, expected_seq)
       /\ expected_seq' = expected_seq + 1
       /\ slots' = [slots EXCEPT ![idx] = [state |-> "Empty", seq |-> 0]]
       /\ UNCHANGED <<pool_packets, inflight_rx, pending_cas>>

\* 2c. EvictStaleSlot: zero-livelock eviction if slot_seq < expected_seq (or restore Ready if > expected_seq)
EvictStaleSlot ==
    /\ expected_seq <= MaxSequence
    /\ LET idx == SlotIdx(expected_seq) IN
       /\ slots[idx].state = "Reading"
       /\ slots[idx].seq # expected_seq
       /\ IF slots[idx].seq < expected_seq
          THEN slots' = [slots EXCEPT ![idx] = [state |-> "Empty", seq |-> 0]]
          ELSE slots' = [slots EXCEPT ![idx] = [state |-> "Ready", seq |-> @.seq]]
       /\ UNCHANGED <<pool_packets, inflight_rx, pending_cas, expected_seq, delivered_seqs>>

-----------------------------------------------------------------------------
Next ==
    \/ (\E p \in Pools, seq \in Sequences : PreCheckWindow(p, seq))
    \/ (\E p \in Pools, seq \in Sequences : BeginReceive(p, seq))
    \/ (\E idx \in SlotIndices : CompleteReceive(idx) \/ AbortStaleReceive(idx))
    \/ BeginCommit
    \/ CompleteCommit
    \/ EvictStaleSlot

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ expected_seq \in 1..(MaxSequence + 1)
    /\ pending_cas \subseteq Sequences
    /\ \A i \in SlotIndices :
        /\ slots[i].state \in {"Empty", "Writing", "Ready", "Reading"}
        /\ slots[i].seq \in (0..MaxSequence)
        /\ inflight_rx[i] \in (0..MaxSequence)
    /\ Len(delivered_seqs) <= MaxSequence

InOrderDelivery ==
    \A i, j \in 1..Len(delivered_seqs) :
        (i < j) => (delivered_seqs[i] < delivered_seqs[j])

WindowBoundSafety ==
    /\ Cardinality({i \in SlotIndices : slots[i].state # "Empty"}) <= WindowSize
    /\ \A i \in SlotIndices :
        (slots[i].state = "Ready") => InLinearWindow(slots[i].seq, expected_seq)

NoDuplicateDelivery ==
    \A i, j \in 1..Len(delivered_seqs) :
        (i # j) => (delivered_seqs[i] # delivered_seqs[j])

DeliveryIsPrefix ==
    \A i \in 1..Len(delivered_seqs) : delivered_seqs[i] = i

=============================================================================
