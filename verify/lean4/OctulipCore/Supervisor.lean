/-!
# OctulipCore.Supervisor
Mirrors `supervisor/memory_supervisor.hpp` multi-producer ownership semantics and bridge leasing:
1. Proves pointer-owned `commitFeedOwned` never publishes another producer's in-flight slot.
2. Exhibits a constructive counterexample showing why the legacy pool-only scan
   `commitFeedPoolOnly` can publish producer `a`'s half-written bank when producer `b` commits.
3. Proves the state machine prevents simultaneous writer/reader ownership of any slot.
4. Models `kStateBridgeLeased` (`bridgeLeased`) and pre-incremented `bridge_lease_count_` /
   `petal_leases_`, proving `releaseHarvestSlot` cannot prematurely harvest or release a leased
   slot while `bridgeLeaseCount > 0` or while a slot is `bridgeLeased`, and that
   `bridgeReleaseLocked` resets petal state/lease and decrements `bridgeLeaseCount` cleanly.
-/

namespace OctulipCore.Supervisor

inductive PetalState where
  | empty
  | writing (owner : Nat)
  | ready (owner : Nat)
  | reading (reader : Nat)
  | harvested
  | harvesting (harvester : Nat)
  | bridgeLeased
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
  | bridgeAcquire : SlotStep .harvested .bridgeLeased
  | bridgeRelease : SlotStep .bridgeLeased .empty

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

-- ============================================================================
-- Bridge Lease Hardening (`kStateBridgeLeased = 7`, `bridge_lease_count_`,
-- `petal_leases_`, `bridge_harvest_acquire_locked`,
-- `bridge_harvest_release_locked`, `release_harvest_slot`)
-- ============================================================================

/-- Pool-level state tracking petal states, `bridge_lease_count_`, and per-petal `petal_leases_`. -/
structure PoolLeaseState where
  slots : TulipState
  bridgeLeaseCount : Nat
  petalLeases : Fin 3 → Nat

def setLease (f : Fin 3 → Nat) (i : Fin 3) (tag : Nat) : Fin 3 → Nat :=
  fun j ↦ if j = i then tag else f j

/-- Pre-increment step at the entry of `bridge_harvest_acquire_locked` before the slot CAS. -/
def bridgeAcquirePreInc (p : PoolLeaseState) : PoolLeaseState :=
  { p with bridgeLeaseCount := p.bridgeLeaseCount + 1 }

/-- CAS completion (or rollback if slot is not `.harvested`) inside `bridge_harvest_acquire_locked`
    following `bridgeAcquirePreInc`. -/
def bridgeAcquireCommitOrRollback (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat) :
    PoolLeaseState × Bool :=
  match p.slots slot with
  | .harvested =>
    ({ p with
       slots := setSlot p.slots slot .bridgeLeased,
       petalLeases := setLease p.petalLeases slot (edgeIdx + 1) }, true)
  | _ =>
    ({ p with bridgeLeaseCount := p.bridgeLeaseCount - 1 }, false)

/-- Combined `bridge_harvest_acquire_locked` targeting `slot` for `edgeIdx`. -/
def bridgeAcquireLocked (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat) :
    PoolLeaseState × Bool :=
  bridgeAcquireCommitOrRollback (bridgeAcquirePreInc p) slot edgeIdx

/-- Models `release_harvest_slot(pool_id)`: returns `(p, false)` immediately whenever
    `bridge_lease_count_ > 0`; otherwise clears the first `.harvesting` petal to `.empty`. -/
def releaseHarvestSlot (p : PoolLeaseState) : PoolLeaseState × Bool :=
  if p.bridgeLeaseCount > 0 then
    (p, false)
  else
    match p.slots 0 with
    | .harvesting _ => ({ p with slots := setSlot p.slots 0 .empty }, true)
    | _ =>
      match p.slots 1 with
      | .harvesting _ => ({ p with slots := setSlot p.slots 1 .empty }, true)
      | _ =>
        match p.slots 2 with
        | .harvesting _ => ({ p with slots := setSlot p.slots 2 .empty }, true)
        | _ => (p, false)

/-- Models `bridge_harvest_release_locked(local_pool, edge_idx)` targeting `slot`.
    Requires matching `owner_tag = edgeIdx + 1` and `kStateBridgeLeased`. -/
def bridgeReleaseLocked (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat) :
    PoolLeaseState × Bool :=
  let ownerTag := edgeIdx + 1
  if p.petalLeases slot = ownerTag then
    match p.slots slot with
    | .bridgeLeased =>
      ({ slots := setSlot p.slots slot .empty,
         bridgeLeaseCount := p.bridgeLeaseCount - 1,
         petalLeases := setLease p.petalLeases slot 0 }, true)
    | _ => (p, false)
  else
    (p, false)

/-- Only `bridgeRelease` can transition out of `bridgeLeased`, so a `bridgeLeased` petal
    cannot be transitioned by `releaseHarvest` or `grantHarvest`. -/
theorem only_bridge_release_exits_bridge_leased {next : PetalState}
    (hstep : SlotStep .bridgeLeased next) : next = .empty := by
  cases hstep
  rfl

/-- Pre-incrementing `bridge_lease_count_` immediately blocks `releaseHarvestSlot`
    even before the petal CAS settles (eliminates TOCTOU harvest race). -/
theorem pre_increment_blocks_release_harvest (p : PoolLeaseState) :
    let pPre := bridgeAcquirePreInc p
    pPre.bridgeLeaseCount > 0 ∧ releaseHarvestSlot pPre = (pPre, false) := by
  dsimp [bridgeAcquirePreInc, releaseHarvestSlot]
  have hpos : p.bridgeLeaseCount + 1 > 0 := by omega
  simp [hpos]

/-- Whenever `bridgeLeaseCount > 0`, `releaseHarvestSlot` fails and leaves the pool unchanged. -/
theorem release_harvest_blocked_when_lease_positive (p : PoolLeaseState)
    (hpos : p.bridgeLeaseCount > 0) :
    releaseHarvestSlot p = (p, false) := by
  unfold releaseHarvestSlot
  simp [hpos]

private theorem setSlot_empty_preserves_bridge_leased (s : TulipState) (k i : Fin 3)
    (hk : ∃ h, s k = .harvesting h) (hi : s i = .bridgeLeased) :
    setSlot s k .empty i = .bridgeLeased := by
  by_cases hki : i = k
  · subst hki
    rcases hk with ⟨h, hkh⟩
    rw [hkh] at hi
    cases hi
  · simp [setSlot, hki, hi]

/-- Even regardless of `bridgeLeaseCount`, `releaseHarvestSlot` never overwrites any petal
    currently in `.bridgeLeased`. -/
theorem release_harvest_preserves_bridge_leased (p : PoolLeaseState) (i : Fin 3)
    (hleased : p.slots i = .bridgeLeased) :
    (releaseHarvestSlot p).1.slots i = .bridgeLeased := by
  unfold releaseHarvestSlot
  split
  · exact hleased
  · split
    · rename_i h0
      exact setSlot_empty_preserves_bridge_leased p.slots 0 i ⟨_, h0⟩ hleased
    · split
      · rename_i h1
        exact setSlot_empty_preserves_bridge_leased p.slots 1 i ⟨_, h1⟩ hleased
      · split
        · rename_i h2
          exact setSlot_empty_preserves_bridge_leased p.slots 2 i ⟨_, h2⟩ hleased
        · exact hleased

/-- Successful `bridgeAcquireLocked` transitions `.harvested` → `.bridgeLeased`, records
    `ownerTag = edgeIdx + 1`, increments `bridgeLeaseCount`, and blocks `releaseHarvestSlot`. -/
theorem bridge_acquire_locked_secures_slot (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat)
    (hharv : p.slots slot = .harvested) :
    let (p', ok) := bridgeAcquireLocked p slot edgeIdx
    ok = true ∧
    p'.slots slot = .bridgeLeased ∧
    p'.petalLeases slot = edgeIdx + 1 ∧
    p'.bridgeLeaseCount = p.bridgeLeaseCount + 1 ∧
    releaseHarvestSlot p' = (p', false) := by
  unfold bridgeAcquireLocked bridgeAcquireCommitOrRollback bridgeAcquirePreInc
  rw [hharv]
  dsimp [setSlot, setLease]
  refine ⟨rfl, ?_, ?_, rfl, ?_⟩
  · simp
  · simp
  · unfold releaseHarvestSlot
    have hpos : p.bridgeLeaseCount + 1 > 0 := by omega
    simp [hpos]

/-- Failed `bridgeAcquireLocked` (slot not `.harvested`) rolls back `bridgeLeaseCount` cleanly. -/
theorem bridge_acquire_locked_rollback_on_miss (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat)
    (hnot : p.slots slot ≠ .harvested) :
    bridgeAcquireLocked p slot edgeIdx = (p, false) := by
  unfold bridgeAcquireLocked bridgeAcquireCommitOrRollback bridgeAcquirePreInc
  cases h : p.slots slot
  case harvested => exact False.elim (hnot h)
  all_goals
    simp

/-- `bridgeReleaseLocked` resets petal state to `.empty`, clears `petalLeases` to `0`,
    decrements `bridgeLeaseCount` by 1, and leaves all other petals untouched. -/
theorem bridge_release_locked_resets_and_decrements
    (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat)
    (hleased : p.slots slot = .bridgeLeased)
    (htag : p.petalLeases slot = edgeIdx + 1)
    (_hcnt : p.bridgeLeaseCount ≥ 1) :
    let (p', ok) := bridgeReleaseLocked p slot edgeIdx
    ok = true ∧
    p'.slots slot = .empty ∧
    p'.petalLeases slot = 0 ∧
    p'.bridgeLeaseCount = p.bridgeLeaseCount - 1 ∧
    (∀ j : Fin 3, j ≠ slot → p'.slots j = p.slots j ∧ p'.petalLeases j = p.petalLeases j) := by
  unfold bridgeReleaseLocked
  simp only [htag, ↓reduceIte, hleased]
  refine ⟨trivial, ?_, ?_, trivial, ?_⟩
  · simp [setSlot]
  · simp [setLease]
  · intro j hne
    simp [setSlot, setLease, hne]

/-- `bridgeReleaseLocked` rejects an incorrect `edgeIdx` owner tag. -/
theorem bridge_release_locked_rejects_wrong_edge
    (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat)
    (hne : p.petalLeases slot ≠ edgeIdx + 1) :
    bridgeReleaseLocked p slot edgeIdx = (p, false) := by
  unfold bridgeReleaseLocked
  simp [hne]

/-- Full acquire-then-release roundtrip restores `bridgeLeaseCount` and leaves `slot` empty. -/
theorem bridge_acquire_release_roundtrip (p : PoolLeaseState) (slot : Fin 3) (edgeIdx : Nat)
    (hharv : p.slots slot = .harvested) :
    let (pAcq, okAcq) := bridgeAcquireLocked p slot edgeIdx
    let (pRel, okRel) := bridgeReleaseLocked pAcq slot edgeIdx
    okAcq = true ∧ okRel = true ∧
    pRel.slots slot = .empty ∧
    pRel.petalLeases slot = 0 ∧
    pRel.bridgeLeaseCount = p.bridgeLeaseCount := by
  unfold bridgeAcquireLocked bridgeAcquireCommitOrRollback bridgeAcquirePreInc bridgeReleaseLocked
  rw [hharv]
  simp [setSlot, setLease]

end OctulipCore.Supervisor
