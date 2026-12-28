/-!
# OctulipCore.TieredMemory
Mirrors `include/memory/tiered_memory.hpp`:
1. `PagedBumpArena`: exact conservation `persisted + dropped = sent` and safe shield reset.
2. `FrozenArena`: `kReclaimingBit` CAS sentinel prevents use-after-free and reader underflow.
-/

namespace OctulipCore.TieredMemory

/-! ## Part A: PagedBumpArena Conservation & Shield Reset Safety -/

structure ArenaCounters where
  sent : Nat
  persisted : Nat
  dropped : Nat
  shieldLiveCount : Nat
  shieldOverflow : Bool
  deriving Repr

def ArenaCounters.init : ArenaCounters :=
  { sent := 0, persisted := 0, dropped := 0, shieldLiveCount := 0, shieldOverflow := false }

def canResetShield (c : ArenaCounters) (mainBelowHwm : Bool) : Bool :=
  (!c.shieldOverflow) && (c.shieldLiveCount == 0) && mainBelowHwm

inductive ArenaStep : ArenaCounters → ArenaCounters → Prop where
  | allocMain (c : ArenaCounters) :
      ArenaStep c { c with sent := c.sent + 1, persisted := c.persisted + 1 }
  | allocShieldNewMission (c : ArenaCounters) :
      ArenaStep c { c with
        sent := c.sent + 1,
        persisted := c.persisted + 1,
        shieldLiveCount := c.shieldLiveCount + 1 }
  | allocShieldExistingMission (c : ArenaCounters) :
      ArenaStep c { c with sent := c.sent + 1, persisted := c.persisted + 1 }
  | allocShieldOverflow (c : ArenaCounters) :
      ArenaStep c { c with
        sent := c.sent + 1,
        persisted := c.persisted + 1,
        shieldOverflow := true }
  | allocDrop (c : ArenaCounters) :
      ArenaStep c { c with sent := c.sent + 1, dropped := c.dropped + 1 }
  | reclaimShieldMission (c : ArenaCounters) (h : c.shieldLiveCount > 0) :
      ArenaStep c { c with shieldLiveCount := c.shieldLiveCount - 1 }
  | resetAll (c : ArenaCounters) :
      ArenaStep c { c with shieldLiveCount := 0, shieldOverflow := false }

inductive ArenaReachable : ArenaCounters → Prop where
  | init : ArenaReachable ArenaCounters.init
  | step {c c' : ArenaCounters} : ArenaReachable c → ArenaStep c c' → ArenaReachable c'

/-- Exact loss accounting holds across every reachable execution trace. -/
theorem conservation_invariant {c : ArenaCounters} (h : ArenaReachable c) :
    c.persisted + c.dropped = c.sent := by
  induction h with
  | init => rfl
  | step _ hs ih =>
    cases hs <;> simp_all <;> omega

/-- Shield buffer may only reset when zero live shield missions remain and no overflow occurred. -/
theorem shield_reset_safe (c : ArenaCounters) (mainBelowHwm : Bool)
    (h : canResetShield c mainBelowHwm = true) :
    c.shieldLiveCount = 0 ∧ c.shieldOverflow = false := by
  unfold canResetShield at h
  simp only [Bool.and_eq_true, Bool.not_eq_true', beq_iff_eq] at h
  exact ⟨h.1.2, h.1.1⟩

/-! ## Part B: FrozenArena `kReclaimingBit` Safety Invariant -/

structure FrozenSlot where
  published : Bool
  missionDone : Bool
  reclaiming : Bool
  readers : Nat
  pagesLive : Bool
  deriving Repr

def FrozenSlot.init : FrozenSlot :=
  { published := false, missionDone := false, reclaiming := true, readers := 0, pagesLive := false }

/-- Safety invariant linking `kReclaimingBit`, publish flag, reader refcount, and OS page lifetime. -/
def FrozenSafe (s : FrozenSlot) : Prop :=
  (s.readers > 0 → s.pagesLive = true ∧ s.reclaiming = false) ∧
  (s.reclaiming = true → s.readers = 0) ∧
  (s.published = true → s.pagesLive = true)

inductive FrozenStep : FrozenSlot → FrozenSlot → Prop where
  | sealAndPublish (s : FrozenSlot) (h : s.reclaiming = true) (hr : s.readers = 0) :
      FrozenStep s { published := true, missionDone := false, reclaiming := false, readers := 0, pagesLive := true }
  | acquireView (s : FrozenSlot) (h : s.reclaiming = false) (hp : s.published = true) (hd : s.missionDone = false) :
      FrozenStep s { s with readers := s.readers + 1 }
  | releaseView (s : FrozenSlot) (h : s.readers > 0) :
      FrozenStep s { s with readers := s.readers - 1 }
  | markMissionDone (s : FrozenSlot) :
      FrozenStep s { s with missionDone := true, published := false }
  | reclaimCompleted (s : FrozenSlot) (hd : s.missionDone = true) (hr : s.readers = 0) :
      FrozenStep s { published := false, missionDone := false, reclaiming := true, readers := 0, pagesLive := false }

inductive FrozenReachable : FrozenSlot → Prop where
  | init : FrozenReachable FrozenSlot.init
  | step {s s' : FrozenSlot} : FrozenReachable s → FrozenStep s s' → FrozenReachable s'

/-- Every reachable `FrozenSlot` preserves zero use-after-free and mutual exclusion with reclamation. -/
theorem frozen_safety_invariant {s : FrozenSlot} (h : FrozenReachable s) :
    FrozenSafe s := by
  induction h with
  | init =>
    refine ⟨?_, ?_, ?_⟩
    · intro hpos; simp [FrozenSlot.init] at hpos
    · intro _; rfl
    · intro hpub; simp [FrozenSlot.init] at hpub
  | step _ hs ih =>
    rcases ih with ⟨hpos, hrec, hpub⟩
    cases hs with
    | sealAndPublish _ _ =>
      exact ⟨fun hp => by simp at hp, fun hr => by simp at hr, fun _ => rfl⟩
    | acquireView hnr hp _ =>
      refine ⟨?_, ?_, hpub⟩
      · intro _; exact ⟨hpub hp, hnr⟩
      · intro hr; simp [hnr] at hr
    | releaseView _ =>
      refine ⟨?_, ?_, hpub⟩
      · intro hgt; exact hpos (by omega)
      · intro hre; have := hrec hre; simp; omega
    | markMissionDone =>
      exact ⟨hpos, hrec, fun hf => by simp at hf⟩
    | reclaimCompleted _ _ =>
      exact ⟨fun hp => by simp at hp, fun _ => rfl, fun hf => by simp at hf⟩

end OctulipCore.TieredMemory
