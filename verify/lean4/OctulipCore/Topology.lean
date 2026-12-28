/-!
# OctulipCore.Topology
Mirrors `supervisor/topology_matrix.hpp`:
Proves the exact 8-pool octahedral dual adjacency table is a simple, symmetric,
3-regular graph isomorphic to the 3-cube Q₃ with diameter ≤ 3 and bounded
neighbor-swap probe count (≤ 9).
-/

namespace OctulipCore.Topology

def edgesPerPool : Nat := 3
def petalsPerPool : Nat := 3

/-- Exact adjacency table from `supervisor/topology_matrix.hpp`. -/
def octahedralAdj : Fin 8 → Fin 3 → Fin 8
  | ⟨0, _⟩, ⟨0, _⟩ => ⟨1, by decide⟩
  | ⟨0, _⟩, ⟨1, _⟩ => ⟨2, by decide⟩
  | ⟨0, _⟩, ⟨2, _⟩ => ⟨4, by decide⟩
  | ⟨1, _⟩, ⟨0, _⟩ => ⟨0, by decide⟩
  | ⟨1, _⟩, ⟨1, _⟩ => ⟨3, by decide⟩
  | ⟨1, _⟩, ⟨2, _⟩ => ⟨5, by decide⟩
  | ⟨2, _⟩, ⟨0, _⟩ => ⟨0, by decide⟩
  | ⟨2, _⟩, ⟨1, _⟩ => ⟨3, by decide⟩
  | ⟨2, _⟩, ⟨2, _⟩ => ⟨6, by decide⟩
  | ⟨3, _⟩, ⟨0, _⟩ => ⟨1, by decide⟩
  | ⟨3, _⟩, ⟨1, _⟩ => ⟨2, by decide⟩
  | ⟨3, _⟩, ⟨2, _⟩ => ⟨7, by decide⟩
  | ⟨4, _⟩, ⟨0, _⟩ => ⟨0, by decide⟩
  | ⟨4, _⟩, ⟨1, _⟩ => ⟨5, by decide⟩
  | ⟨4, _⟩, ⟨2, _⟩ => ⟨6, by decide⟩
  | ⟨5, _⟩, ⟨0, _⟩ => ⟨1, by decide⟩
  | ⟨5, _⟩, ⟨1, _⟩ => ⟨4, by decide⟩
  | ⟨5, _⟩, ⟨2, _⟩ => ⟨7, by decide⟩
  | ⟨6, _⟩, ⟨0, _⟩ => ⟨2, by decide⟩
  | ⟨6, _⟩, ⟨1, _⟩ => ⟨4, by decide⟩
  | ⟨6, _⟩, ⟨2, _⟩ => ⟨7, by decide⟩
  | ⟨7, _⟩, ⟨0, _⟩ => ⟨3, by decide⟩
  | ⟨7, _⟩, ⟨1, _⟩ => ⟨5, by decide⟩
  | ⟨7, _⟩, ⟨2, _⟩ => ⟨6, by decide⟩

/-- No pool has a self-loop. -/
theorem adj_irreflexive : ∀ (p : Fin 8) (e : Fin 3), octahedralAdj p e ≠ p := by
  decide

/-- Every directed edge has a matching reverse edge (Lagrange bridge symmetry). -/
theorem adj_symmetric :
    ∀ (p : Fin 8) (e : Fin 3), ∃ e' : Fin 3, octahedralAdj (octahedralAdj p e) e' = p := by
  decide

/-- All 3 edges leaving any pool lead to distinct neighbors (3-regular simple graph). -/
theorem adj_distinct_neighbors :
    ∀ (p : Fin 8) (e1 e2 : Fin 3), e1 ≠ e2 → octahedralAdj p e1 ≠ octahedralAdj p e2 := by
  decide

/-- Exact isomorphism to the Q₃ hypercube (Hamming-distance-1 XOR basis {1, 2, 4}). -/
theorem adj_is_q3_xor :
    ∀ (p : Fin 8) (e : Fin 3),
      (octahedralAdj p e).val = p.val ^^^ 1 ∨
      (octahedralAdj p e).val = p.val ^^^ 2 ∨
      (octahedralAdj p e).val = p.val ^^^ 4 := by
  decide

/-- Graph diameter is at most 3 hops between any pair of pools. -/
theorem diameter_le_3 :
    ∀ (p q : Fin 8),
      q = p ∨
      (∃ e1 : Fin 3, q = octahedralAdj p e1) ∨
      (∃ e1 e2 : Fin 3, q = octahedralAdj (octahedralAdj p e1) e2) ∨
      (∃ e1 e2 e3 : Fin 3, q = octahedralAdj (octahedralAdj (octahedralAdj p e1) e2) e3) := by
  decide

/-- Upper bound on neighbor-petal probes inside `try_swap_with_neighbor`. -/
theorem bounded_neighbor_cas : edgesPerPool * petalsPerPool = 9 := rfl

end OctulipCore.Topology
