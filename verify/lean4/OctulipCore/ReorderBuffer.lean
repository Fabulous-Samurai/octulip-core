/-!
# OctulipCore.ReorderBuffer
Mirrors `protocol/reorder_buffer.hpp`:
1. Post-CAS window re-check prevents stale sequence numbers from publishing as `ready`.
2. `commitNext` stale-slot eviction clears any `slot_seq < expected` back to `empty`.
3. Valid commits strictly preserve the gap-free in-order prefix `1..expected`.
-/

namespace OctulipCore.ReorderBuffer

inductive SlotState where
  | empty
  | writing
  | ready (seq : Nat)
  | reading
  deriving DecidableEq, Repr

structure RobState where
  windowSize : Nat
  expected : Nat
  delivered : List Nat
  slot : Nat → SlotState

def setRobSlot (f : Nat → SlotState) (idx : Nat) (st : SlotState) : Nat → SlotState :=
  fun k => if k = idx then st else f k

/-- Post-CAS window check inside `receive_packet`. -/
def receiveAfterCas (r : RobState) (idx seq : Nat) : RobState :=
  if seq < r.expected || seq >= r.expected + r.windowSize then
    { r with slot := setRobSlot r.slot idx .empty }
  else
    { r with slot := setRobSlot r.slot idx (.ready seq) }

/-- Stale eviction inside `commit_next` when `slot_seq < expected`. -/
def evictStale (r : RobState) (idx : Nat) : RobState :=
  match r.slot idx with
  | .ready s =>
    if s < r.expected then { r with slot := setRobSlot r.slot idx .empty } else r
  | _ => r

/-- In-order commit step when `slot idx = ready expected`. -/
def commitNext (r : RobState) (idx : Nat) : RobState :=
  match r.slot idx with
  | .ready s =>
    if s = r.expected then
      { r with
        slot := setRobSlot r.slot idx .empty,
        delivered := r.delivered ++ [r.expected],
        expected := r.expected + 1 }
    else
      r
  | _ => r

/-- Post-CAS window re-check always rejects stale packets (`seq < expected`) and releases the slot. -/
theorem receive_rejects_stale (r : RobState) (idx seq : Nat) (h : seq < r.expected) :
    (receiveAfterCas r idx seq).slot idx = .empty := by
  unfold receiveAfterCas
  have hcond : (seq < r.expected || seq >= r.expected + r.windowSize) = true := by
    simp [h]
  simp [hcond, setRobSlot]

/-- Evicting a stale slot clears it to `empty` without advancing `expected` (no livelock). -/
theorem stale_eviction_clears_slot (r : RobState) (idx s : Nat)
    (hs : r.slot idx = .ready s) (hlt : s < r.expected) :
    (evictStale r idx).slot idx = .empty ∧ (evictStale r idx).expected = r.expected := by
  unfold evictStale
  rw [hs]
  simp [hlt, setRobSlot]

/-- Helper: appending `start + len` to `List.range' start len` extends the contiguous range by 1. -/
private theorem range'_append_one (start len : Nat) :
    List.range' start len ++ [start + len] = List.range' start (len + 1) := by
  rw [List.range'_concat]
  simp

/-- Strict gap-free in-order prefix delivery is preserved across `commitNext`. -/
theorem commit_preserves_prefix (r : RobState) (idx : Nat)
    (hexp : r.expected ≥ 1)
    (hslot : r.slot idx = .ready r.expected)
    (hpref : r.delivered = List.range' 1 (r.expected - 1)) :
    (commitNext r idx).delivered = List.range' 1 ((commitNext r idx).expected - 1) := by
  unfold commitNext
  rw [hslot]
  simp only [↓reduceIte, hpref]
  have hlen : 1 + (r.expected - 1) = r.expected := by omega
  have hgoal : r.expected + 1 - 1 = (r.expected - 1) + 1 := by omega
  rw [hgoal, ← range'_append_one 1 (r.expected - 1), hlen]

end OctulipCore.ReorderBuffer
