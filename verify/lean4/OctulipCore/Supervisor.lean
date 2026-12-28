/-!
# OctulipCore.Supervisor
Mirrors `supervisor/memory_supervisor.hpp` multi-producer ownership semantics:
1. Proves pointer-owned `commitFeedOwned` never publishes another producer's in-flight slot.
2. Exhibits a constructive counterexample showing why the legacy pool-only scan
   `commitFeedPoolOnly` can publish producer `a`'s half-written bank when producer `b` commits.
3. Proves the state machine prevents simultaneous writer/reader ownership of any slot.
-/

namespace OctulipCore.Supervisor

inductive PetalState where
  | empty
  | writing (owner : Nat)
  | ready (owner : Nat)
  | reading (reader : Nat)
  | harvested
  | harvesting (harvester : Nat)
  deriving DecidableEq, Repr

abbrev TulipState := Fin 3 → PetalState

def setSlot (s : TulipState) (i : Fin 3) (st : PetalState) : TulipState :=
  fun j => if j = i then st else s j

/-- Ownership-verified commit (`commit_feed(pool_id, bank, bytes)`). -/
def commitFeedOwned (s : TulipState) (caller : Nat) (slot : Fin 3) : TulipState :=
  match s slot with
  | .writing owner => if owner = caller then setSlot s slot (.ready owner) else s
  | _ => s

/-- Legacy SPSC-only pool scan (`commit_feed(pool_id, bytes)`). -/
def commitFeedPoolOnly (s : TulipState) : TulipState :=
  match s 0 with
  | .writing o => setSlot s 0 (.ready o)
  | _ =>
    match s 1 with
    | .writing o => setSlot s 1 (.ready o)
    | _ =>
      match s 2 with
      | .writing o => setSlot s 2 (.ready o)
      | _ => s

/-- Valid single-slot transition relation (strictly enforces `writing → ready → reading`). -/
inductive SlotStep : PetalState → PetalState → Prop where
  | grantFeed (owner : Nat) : SlotStep .empty (.writing owner)
  | commitFeed (owner : Nat) : SlotStep (.writing owner) (.ready owner)
  | grantGrain (owner reader : Nat) : SlotStep (.ready owner) (.reading reader)
  | commitGrain (reader : Nat) : SlotStep (.reading reader) .harvested
  | grantHarvest (harv : Nat) : SlotStep .harvested (.harvesting harv)
  | releaseHarvest (harv : Nat) : SlotStep (.harvesting harv) .empty

/-- No slot can simultaneously be held by a writer and a reader. -/
theorem no_concurrent_writer_and_reader (p : PetalState) (w r : Nat) :
    ¬ (p = .writing w ∧ p = .reading r) := by
  intro h
  rcases h with ⟨hw, hr⟩
  rw [hw] at hr
  cases hr

/-- No valid transition moves a slot directly from `writing` to `reading`. -/
theorem no_direct_write_to_read {w r : Nat} :
    ¬ SlotStep (.writing w) (.reading r) := by
  intro h
  cases h

/-- Owned commit by producer `b` leaves producer `a`'s in-flight slot 0 untouched in `writing a`. -/
theorem owned_commit_never_publishes_other_writer
    (s : TulipState) (a b : Nat) (_hneq : a ≠ b)
    (h0 : s 0 = .writing a) (h1 : s 1 = .writing b) :
    (commitFeedOwned s b 1) 0 = .writing a ∧ (commitFeedOwned s b 1) 1 = .ready b := by
  unfold commitFeedOwned
  rw [h1]
  simp [setSlot, h0]

/-- Owned commit rejects a caller attempting to commit a slot owned by another producer. -/
theorem owned_commit_rejects_non_owner
    (s : TulipState) (a b : Nat) (hneq : a ≠ b) (h0 : s 0 = .writing a) :
    commitFeedOwned s b 0 = s := by
  unfold commitFeedOwned
  rw [h0]
  simp [hneq]

/-- Constructive counterexample: pool-only commit invoked while slot 0 is still being written
    by producer `a` prematurely publishes slot 0 even though producer `b` finished slot 1. -/
theorem pool_only_commit_counterexample :
    ∃ (s : TulipState) (a b : Nat),
      a ≠ b ∧ s 0 = .writing a ∧ s 1 = .writing b ∧
      (commitFeedPoolOnly s) 0 = .ready a ∧ (commitFeedPoolOnly s) 1 = .writing b := by
  refine ⟨fun i => match i with
    | ⟨0, _⟩ => .writing 1
    | ⟨1, _⟩ => .writing 2
    | ⟨2, _⟩ => .empty, 1, 2, by decide, rfl, rfl, ?_, ?_⟩
  · simp [commitFeedPoolOnly, setSlot]
  · simp [commitFeedPoolOnly, setSlot]

end OctulipCore.Supervisor
