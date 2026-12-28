/-!
# OctulipCore.ShmIpc
Formalizes cross-process shared-memory IPC contracts (`include/ipc/shm_arena.hpp`,
`include/ipc/shm_spsc_channel.hpp`):
1. `attachValid` strictly rejects any `layoutHash` mismatch or unready header.
2. Index-based slot offset addressing (`headerBytes + (idx % cap) * slotBytes`)
   never escapes the mapped payload bounds.
3. SPSC ring occupancy invariant (`tail ≤ head ∧ head - tail ≤ cap`) is preserved
   across both `push` and `pop`.
-/

namespace OctulipCore.ShmIpc

structure ShmHeader where
  magic : Nat
  version : Nat
  payloadBytes : Nat
  layoutHash : Nat
  ready : Bool
  deriving DecidableEq, Repr

def attachHeader (expectedMagic expectedVer reqBytes expectedHash : Nat) (h : ShmHeader) :
    Option ShmHeader :=
  if h.magic = expectedMagic && h.version = expectedVer &&
     h.payloadBytes ≥ reqBytes && h.layoutHash = expectedHash && h.ready then
    some h
  else
    none

/-- Mismatched `layoutHash` is unconditionally rejected on attach. -/
theorem attach_rejects_layout_mismatch (magic ver req hash : Nat) (h : ShmHeader)
    (hne : h.layoutHash ≠ hash) :
    attachHeader magic ver req hash h = none := by
  unfold attachHeader
  simp [hne]

/-- Uninitialized (`ready = false`) shared-memory headers are unconditionally rejected. -/
theorem attach_rejects_unready (magic ver req hash : Nat) (h : ShmHeader)
    (hnot : h.ready = false) :
    attachHeader magic ver req hash h = none := by
  unfold attachHeader
  simp [hnot]

/-- Slot offset addressing stays strictly within mapped `[headerBytes, headerBytes + cap * slotBytes]`. -/
theorem shm_slot_offset_in_bounds (headerBytes cap slotBytes idx : Nat) (hcap : cap > 0) :
    headerBytes + ((idx % cap) + 1) * slotBytes ≤ headerBytes + cap * slotBytes := by
  have hmod : idx % cap < cap := Nat.mod_lt idx hcap
  have hle : idx % cap + 1 ≤ cap := Nat.succ_le_of_lt hmod
  have hmul : (idx % cap + 1) * slotBytes ≤ cap * slotBytes := Nat.mul_le_mul_right slotBytes hle
  omega

/-- Valid `push` and `pop` transitions preserve the bounded SPSC occupancy invariant. -/
theorem shm_spsc_count_bounded (head tail cap : Nat)
    (hlo : tail ≤ head) (hhi : head - tail ≤ cap) :
    (head - tail < cap → tail ≤ head + 1 ∧ (head + 1) - tail ≤ cap) ∧
    (tail < head → tail + 1 ≤ head ∧ head - (tail + 1) ≤ cap) := by
  constructor
  · intro hfree; omega
  · intro hnonempty; omega

end OctulipCore.ShmIpc
