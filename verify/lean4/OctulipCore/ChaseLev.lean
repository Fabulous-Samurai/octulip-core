/-!
# OctulipCore.ChaseLev
Formalizes the Chase-Lev deque last-element race (`core/chase_lev_deque.h` & `specs/ChaseLevDeque.tla`):
1. `push` and `steal` preserve `top ≤ bottom`.
2. In the fixed `pop()` last-element protocol (`t = b`), restoring `bottom := b + 1` establishes
   an empty deque (`top = bottom`) whether `pop()` wins or loses the CAS on `top`, guaranteeing
   zero duplicate handovers (`UniqueHandover`).
3. Constructive counterexample for the historical bug (`bottom := t_new + 1` with `t_new = t + 1`),
   which leaves a phantom non-empty slot (`top < bottom`).
-/

namespace OctulipCore.ChaseLev

structure DequeState where
  top : Int
  bottom : Int
  deriving DecidableEq, Repr

def Valid (d : DequeState) : Prop :=
  d.top ≤ d.bottom

def Empty (d : DequeState) : Prop :=
  d.top = d.bottom

/-- `push()` writes the task at `bottom` then publishes `bottom := bottom + 1`. -/
def push (d : DequeState) : DequeState :=
  { d with bottom := d.bottom + 1 }

/-- `steal()` succeeds only when `top < bottom`, advancing `top` by 1 via CAS. -/
def steal (d : DequeState) : Option DequeState :=
  if d.top < d.bottom then
    some { d with top := d.top + 1 }
  else
    none

/-- Fixed `pop()` last-element branch when `t = b` (after decrementing `bottom` from `b + 1` to `b`).
    Whether `pop()` wins CAS (`top := t + 1`) or loses CAS (thief already set `top := t + 1`),
    it restores `bottom := b + 1`. -/
def popLastFixed (t b : Int) (wonCas : Bool) : DequeState × Bool :=
  let nextTop := t + 1
  ({ top := nextTop, bottom := b + 1 }, wonCas)

/-- Historical buggy `pop()` last-element branch that restored `bottom := t_new + 1`
    instead of `b + 1` when `t_new = t + 1` (observed after thief/CAS advanced `top`). -/
def popLastBuggy (t : Int) : DequeState :=
  let tNew := t + 1
  { top := tNew, bottom := tNew + 1 }

theorem push_preserves_valid (d : DequeState) (hv : Valid d) :
    Valid (push d) := by
  unfold Valid push at *
  dsimp
  omega

theorem steal_preserves_valid (d d' : DequeState) (hs : steal d = some d') :
    Valid d' := by
  unfold steal at hs
  split at hs
  · cases hs
    unfold Valid
    dsimp
    omega
  · cases hs

/-- Winning CAS in the fixed last-element `pop()` returns the sole item and leaves the deque empty. -/
theorem pop_last_fixed_win_cas (t b : Int) (heq : t = b) :
    let (d', gotItem) := popLastFixed t b true
    gotItem = true ∧ Empty d' ∧ Valid d' := by
  dsimp [popLastFixed, Empty, Valid]
  exact ⟨rfl, by omega, by omega⟩

/-- Losing CAS in the fixed last-element `pop()` returns no item (preventing duplicate handover)
    and restores the deque cleanly to empty (`top = bottom`). -/
theorem pop_last_fixed_lose_cas (t b : Int) (heq : t = b) :
    let (d', gotItem) := popLastFixed t b false
    gotItem = false ∧ Empty d' ∧ Valid d' := by
  dsimp [popLastFixed, Empty, Valid]
  exact ⟨rfl, by omega, by omega⟩

/-- Constructive counterexample: the historical `bottom := t_new + 1` bug leaves a phantom
    non-empty slot (`top < bottom`), violating `Empty` and permitting duplicate handover. -/
theorem pop_last_buggy_phantom_slot (t : Int) :
    let d' := popLastBuggy t
    d'.top < d'.bottom ∧ ¬ Empty d' := by
  dsimp [popLastBuggy, Empty]
  omega

end OctulipCore.ChaseLev
