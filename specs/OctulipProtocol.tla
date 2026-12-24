--------------------------- MODULE OctulipProtocol ---------------------------
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    NumPools,
    MaxSequence,
    WindowSize

VARIABLES
    pool_packets,
    reorder_buffer,
    expected_seq,
    delivered_seqs

vars == <<pool_packets, reorder_buffer, expected_seq, delivered_seqs>>

Pools == 0..(NumPools - 1)
Sequences == 1..MaxSequence

-----------------------------------------------------------------------------
Init ==
    /\ pool_packets \in [Pools -> SUBSET Sequences]
    /\ \A s \in Sequences : \E p \in Pools : s \in pool_packets[p]
    /\ \A p1, p2 \in Pools : (p1 # p2) => (pool_packets[p1] \cap pool_packets[p2] = {})
    /\ reorder_buffer = {}
    /\ expected_seq = 1
    /\ delivered_seqs = <<>>

-----------------------------------------------------------------------------
ReceivePacket(p, seq) ==
    /\ seq \in pool_packets[p]
    /\ Cardinality(reorder_buffer) < WindowSize
    /\ seq >= expected_seq
    /\ seq < expected_seq + WindowSize
    /\ reorder_buffer' = reorder_buffer \cup {seq}
    /\ pool_packets' = [pool_packets EXCEPT ![p] = @ \ {seq}]
    /\ UNCHANGED <<expected_seq, delivered_seqs>>

CommitNextPacket ==
    /\ expected_seq \in reorder_buffer
    /\ reorder_buffer' = reorder_buffer \ {expected_seq}
    /\ delivered_seqs' = Append(delivered_seqs, expected_seq)
    /\ expected_seq' = expected_seq + 1
    /\ UNCHANGED <<pool_packets>>

-----------------------------------------------------------------------------
Next ==
    \/ (\E p \in Pools, seq \in Sequences : ReceivePacket(p, seq))
    \/ CommitNextPacket

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ expected_seq \in 1..(MaxSequence + 1)
    /\ reorder_buffer \subseteq Sequences
    /\ Cardinality(reorder_buffer) <= WindowSize
    /\ Len(delivered_seqs) <= MaxSequence

InOrderDelivery ==
    \A i, j \in 1..Len(delivered_seqs) :
        (i < j) => (delivered_seqs[i] < delivered_seqs[j])

WindowBoundSafety ==
    Cardinality(reorder_buffer) <= WindowSize

NoDuplicateDelivery ==
    \A i, j \in 1..Len(delivered_seqs) :
        (i # j) => (delivered_seqs[i] # delivered_seqs[j])

\* v3 FIX: eski form <<i \in S |-> i>> geçersiz TLA+ idi (sequence-builder
\* yok; [x \in S |-> x] ise FUNCTION üretir, sequence değil). Doğru ve
\* güçlü form: her pozisyonda değeri kendi indeksi — hem sıra hem kapsam.
DeliveryIsPrefix ==
    \A i \in 1..Len(delivered_seqs) : delivered_seqs[i] = i

=============================================================================
