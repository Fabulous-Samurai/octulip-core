/-!
# OctulipCore.SpscTheorem
Formalizes the Theorem 3.3 bounded SPSC zero-drop capacity guarantee (`K = 64`, `K_min = 32`).
-/

namespace OctulipCore.SpscTheorem

/-- Remaining free capacity and drop count after pushing `prod` packets into a ring of size `K`
    holding `occ` items during a cold-core flush stall. -/
def droppedAfterBurst (K occ prod : Nat) : Nat :=
  (occ + prod) - K

def persistedAfterBurst (K occ prod : Nat) : Nat :=
  min prod (K - occ)

/-- When initial occupancy plus burst packets fit inside `K`, zero packets are dropped. -/
theorem spsc_zero_drop (K occ prod : Nat) (hfit : occ + prod ≤ K) :
    droppedAfterBurst K occ prod = 0 := by
  unfold droppedAfterBurst
  omega

/-- Exact conservation holds unconditionally when `occ ≤ K`: `persisted + dropped = prod`. -/
theorem spsc_conservation (K occ prod : Nat) (hocc : occ ≤ K) :
    persistedAfterBurst K occ prod + droppedAfterBurst K occ prod = prod := by
  unfold persistedAfterBurst droppedAfterBurst
  omega

/-- Specialization to Octulip's 64-slot ring and `K_min = 32` cold-plane stall bound. -/
theorem k_min_32_zero_drop (occ prod : Nat) (hocc : occ ≤ 32) (hprod : prod ≤ 32) :
    droppedAfterBurst 64 occ prod = 0 ∧ persistedAfterBurst 64 occ prod = prod := by
  unfold droppedAfterBurst persistedAfterBurst
  omega

end OctulipCore.SpscTheorem
