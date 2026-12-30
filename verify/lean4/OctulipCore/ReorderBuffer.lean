/-!
# OctulipCore.ReorderBuffer
Mirrors `protocol/reorder_buffer.hpp`:
1. Post-CAS window re-check prevents stale sequence numbers from publishing as `ready`.
2. `commitNext` stale-slot eviction clears any `slot_seq < expected` back to `empty`.
3. Valid commits strictly preserve the gap-free in-order prefix `1..expected`.
4. Overflow-safe `maxSeq` (`UINT32_MAX = 2^32 - 1`) and widened `Nat`/`uint64_t` window
   bounds prove `seq < maxSeq` holds across `receiveBounded` and `commitNextBounded`, and
   `expected` saturates at `maxSeq` without wrapping to `0`.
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

-- ============================================================================
-- Overflow-Safe Linear Monotonic Sequence Bounds (`1..UINT32_MAX-1`)
-- ============================================================================

/-- `UINT32_MAX` (`2^32 - 1`), the exclusive upper bound on valid packet sequence numbers. -/
def maxSeq : Nat := 2 ^ 32 - 1

/-- `2^32` modulus of `uint32_t`. -/
def u32Mod : Nat := 2 ^ 32

/-- Widened (`uint64_t` / `Nat`) window acceptance predicate matching `receive_packet`. -/
def inBoundedWindow (expected windowSize seq : Nat) : Bool :=
  seq < maxSeq && expected < maxSeq && expected ≤ seq && seq < expected + windowSize

/-- Overflow-safe `receive_packet` model with `maxSeq` and widened window bounds. -/
def receiveBounded (r : RobState) (idx seq : Nat) : RobState :=
  if inBoundedWindow r.expected r.windowSize seq then
    { r with slot := setRobSlot r.slot idx (.ready seq) }
  else
    { r with slot := setRobSlot r.slot idx .empty }

/-- Overflow-safe `commit_next` model enforcing `expected < maxSeq`. -/
def commitNextBounded (r : RobState) (idx : Nat) : RobState :=
  if r.expected < maxSeq then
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
  else
    r

/-- Widened `uint64_t` window addition `expected + windowSize` never overflows 64 bits. -/
theorem widened_window_u64_no_overflow (expected windowSize : Nat)
    (hexp : expected < maxSeq) (hwin : windowSize ≤ u32Mod) :
    expected + windowSize < 2 ^ 64 := by
  unfold maxSeq u32Mod at *
  omega

/-- Near `maxSeq`, naive 32-bit `(expected + windowSize) % 2^32` wraps and falsely rejects
    valid in-window `seq`, while widened `inBoundedWindow` accepts it cleanly. -/
theorem widened_window_vs_u32_wrap :
    let expected := maxSeq - 4
    let windowSize := 16
    let seq := maxSeq - 1
    inBoundedWindow expected windowSize seq = true ∧
    (expected + windowSize) % u32Mod ≤ seq := by
  decide

/-- `receiveBounded` rejects any sequence number `≥ maxSeq` or when `expected ≥ maxSeq`. -/
theorem receive_bounded_rejects_ge_maxSeq (r : RobState) (idx seq : Nat)
    (h : seq ≥ maxSeq ∨ r.expected ≥ maxSeq) :
    (receiveBounded r idx seq).slot idx = .empty := by
  unfold receiveBounded inBoundedWindow
  rcases h with hseq | hexp
  · have hlt : ¬ (seq < maxSeq) := by omega
    simp [hlt, setRobSlot]
  · have hlt : ¬ (r.expected < maxSeq) := by omega
    simp [hlt, setRobSlot]

/-- Any slot published as `ready s` by `receiveBounded` satisfies `s < maxSeq` and is in-window. -/
theorem receive_bounded_slot_bounds (r : RobState) (idx seq s : Nat)
    (hready : (receiveBounded r idx seq).slot idx = .ready s) :
    s = seq ∧ s < maxSeq ∧ r.expected ≤ s ∧ s < r.expected + r.windowSize := by
  unfold receiveBounded inBoundedWindow at hready
  split at hready
  · rename_i hwin
    simp [setRobSlot] at hready
    simp only [Bool.and_eq_true, decide_eq_true_eq] at hwin
    rcases hwin with ⟨⟨⟨hs, _⟩, hlo⟩, hhi⟩
    omega
  · simp [setRobSlot] at hready

/-- `receiveBounded` preserves the invariant that every `.ready s` slot has `s < maxSeq`. -/
theorem receive_bounded_preserves_slot_lt_maxSeq (r : RobState) (idx seq : Nat)
    (hinv : ∀ k s, r.slot k = .ready s → s < maxSeq) :
    ∀ k s, (receiveBounded r idx seq).slot k = .ready s → s < maxSeq := by
  intro k s hk
  by_cases hki : k = idx
  · subst hki
    exact (receive_bounded_slot_bounds r k seq s hk).2.1
  · unfold receiveBounded at hk
    split at hk
    · simp [setRobSlot, hki] at hk
      exact hinv k s hk
    · simp [setRobSlot, hki] at hk
      exact hinv k s hk

/-- `commitNextBounded` preserves the invariant that every `.ready s` slot has `s < maxSeq`. -/
theorem commit_next_bounded_preserves_slot_lt_maxSeq (r : RobState) (idx : Nat)
    (hinv : ∀ k s, r.slot k = .ready s → s < maxSeq) :
    ∀ k s, (commitNextBounded r idx).slot k = .ready s → s < maxSeq := by
  intro k s hk
  unfold commitNextBounded at hk
  split at hk
  · cases hslot : r.slot idx <;> rw [hslot] at hk
    case ready sq =>
      dsimp at hk
      split at hk
      · by_cases hki : k = idx
        · subst hki
          simp [setRobSlot] at hk
        · simp [setRobSlot, hki] at hk
          exact hinv k s hk
      · exact hinv k s hk
    all_goals exact hinv k s hk
  · exact hinv k s hk

/-- Across `commitNextBounded`, `expected` stays strictly within `1..maxSeq`, fits in `uint32_t`
    without modulo wraparound, and never wraps to `0`. -/
theorem commit_next_bounded_never_wraps_to_zero (r : RobState) (idx : Nat)
    (hlo : 1 ≤ r.expected) (hhi : r.expected ≤ maxSeq) :
    let r' := commitNextBounded r idx
    1 ≤ r'.expected ∧ r'.expected ≤ maxSeq ∧
    r'.expected % u32Mod = r'.expected ∧
    r'.expected ≠ 0 ∧ r'.expected % u32Mod ≠ 0 := by
  unfold commitNextBounded
  by_cases hlt : r.expected < maxSeq
  · simp only [hlt, ↓reduceIte]
    cases hslot : r.slot idx
    case ready s =>
      dsimp
      by_cases heq : s = r.expected
      · simp only [heq, ↓reduceIte]
        have hltMod : r.expected + 1 < u32Mod := by unfold maxSeq u32Mod at *; omega
        have hmod : (r.expected + 1) % u32Mod = r.expected + 1 := Nat.mod_eq_of_lt hltMod
        omega
      · simp only [heq, ↓reduceIte]
        have hltMod : r.expected < u32Mod := by unfold maxSeq u32Mod at *; omega
        have hmod : r.expected % u32Mod = r.expected := Nat.mod_eq_of_lt hltMod
        omega
    all_goals
      dsimp
      have hltMod : r.expected < u32Mod := by unfold maxSeq u32Mod at *; omega
      have hmod : r.expected % u32Mod = r.expected := Nat.mod_eq_of_lt hltMod
      omega
  · simp only [hlt, ↓reduceIte]
    have hltMod : r.expected < u32Mod := by unfold maxSeq u32Mod at *; omega
    have hmod : r.expected % u32Mod = r.expected := Nat.mod_eq_of_lt hltMod
    omega

/-- Concrete `UInt32` step safety: incrementing `expected < UINT32_MAX` in 32-bit arithmetic
    never wraps to `0`. -/
theorem u32_expected_step_no_wrap (e : UInt32)
    (hlo : 1 ≤ e.toNat) (hhi : e.toNat < maxSeq) :
    (e + 1).toNat = e.toNat + 1 ∧ (e + 1).toNat ≤ maxSeq ∧ e + 1 ≠ 0 := by
  have hmod : (e.toNat + 1) % UInt32.size = e.toNat + 1 := by
    have hsz : UInt32.size = 2 ^ 32 := rfl
    unfold maxSeq at hhi
    exact Nat.mod_eq_of_lt (by omega)
  have hadd : (e + 1).toNat = e.toNat + 1 := by
    rw [UInt32.toNat_add]
    simpa [UInt32.toNat_one] using hmod
  refine ⟨hadd, by omega, ?_⟩
  intro hz
  have h0 : (e + 1).toNat = 0 := by simp [hz]
  omega

/-- Overflow-safe `commitNextBounded` preserves the strict gap-free `1..expected` prefix. -/
theorem commit_next_bounded_preserves_prefix (r : RobState) (idx : Nat)
    (hlo : r.expected ≥ 1) (hhi : r.expected < maxSeq)
    (hslot : r.slot idx = .ready r.expected)
    (hpref : r.delivered = List.range' 1 (r.expected - 1)) :
    (commitNextBounded r idx).delivered = List.range' 1 ((commitNextBounded r idx).expected - 1) := by
  unfold commitNextBounded
  simp only [hhi, ↓reduceIte, hslot, hpref]
  have hlen : 1 + (r.expected - 1) = r.expected := by omega
  have hgoal : r.expected + 1 - 1 = (r.expected - 1) + 1 := by omega
  rw [hgoal, ← range'_append_one 1 (r.expected - 1), hlen]

end OctulipCore.ReorderBuffer
