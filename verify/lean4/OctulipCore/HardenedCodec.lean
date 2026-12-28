import Std.Tactic.BVDecide

/-!
# OctulipCore.HardenedCodec
Formalizes the v2.4.0 fixes in `security/hardened_codec.hpp`:
1. Per-block counter input injectivity (`i ≠ j → ctr(seq, salt, i, meta) ≠ ctr(seq, salt, j, meta)`),
   eliminating the historical 3-block keystream reuse (`C0 ^ C1 = P0 ^ P1`).
2. `128 → 64` XOR fold tag sensitivity to both lower and upper 64-bit halves,
   eliminating the `c2` upper-64b (`byte 40`) integrity blind spot.
3. Encrypted flag bit (`flags |= 0x01u`) sets bit 0 while preserving upper metadata bits.
-/

namespace OctulipCore.HardenedCodec

/-- Unique counter-block tuple fed to each of the 3 16-byte blocks of a 48-byte cell payload. -/
def ctrBlockInput (seq : UInt64) (salt : UInt32) (blk : Fin 3) (poolMeta : UInt32) :
    UInt64 × UInt32 × Nat × UInt32 :=
  (seq, salt, blk.val, poolMeta)

/-- Different payload blocks always receive distinct counter-block inputs (domain separation). -/
theorem ctr_block_injective (seq : UInt64) (salt : UInt32) (poolMeta : UInt32)
    (i j : Fin 3) (hne : i ≠ j) :
    ctrBlockInput seq salt i poolMeta ≠ ctrBlockInput seq salt j poolMeta := by
  unfold ctrBlockInput
  intro h
  have hval : i.val = j.val := by
    have := congrArg (fun t => t.2.2.1) h
    exact this
  exact hne (Fin.ext hval)

/-- Final `128 → 64` XOR tag fold matching `HardenedCodec`'s `x86_tag` / `arm_tag`. -/
def foldTag128To64 (lo hi : UInt64) : UInt64 :=
  lo ^^^ hi

/-- Any change in the lower 64 bits strictly changes the 64-bit folded tag. -/
theorem fold_tag_sensitive_lo (lo lo' hi : UInt64) (hne : lo ≠ lo') :
    foldTag128To64 lo hi ≠ foldTag128To64 lo' hi := by
  unfold foldTag128To64
  intro h
  apply hne
  apply UInt64.eq_of_toBitVec_eq
  have hb := congrArg UInt64.toBitVec h
  simp only [UInt64.toBitVec_xor] at hb
  have hx := congrArg (fun x => x ^^^ hi.toBitVec) hb
  simp [BitVec.xor_assoc, BitVec.xor_self, BitVec.xor_zero] at hx
  exact hx

/-- Any change in the upper 64 bits strictly changes the 64-bit folded tag
    (closes the historical `c2` upper-64b / `byte 40` blind spot). -/
theorem fold_tag_sensitive_hi (lo hi hi' : UInt64) (hne : hi ≠ hi') :
    foldTag128To64 lo hi ≠ foldTag128To64 lo hi' := by
  unfold foldTag128To64
  intro h
  apply hne
  apply UInt64.eq_of_toBitVec_eq
  have hb := congrArg UInt64.toBitVec h
  simp only [UInt64.toBitVec_xor] at hb
  have hx := congrArg (fun x => lo.toBitVec ^^^ x) hb
  simp [← BitVec.xor_assoc, BitVec.xor_self, BitVec.zero_xor] at hx
  exact hx

/-- Setting the encrypted bit via `flags |= 0x01u` guarantees bit 0 is set. -/
theorem flags_encrypted_bit_set (flags : UInt8) :
    (flags ||| 1) &&& 1 = 1 := by
  apply UInt8.eq_of_toBitVec_eq
  simp only [UInt8.toBitVec_and, UInt8.toBitVec_or]
  bv_decide

/-- Setting bit 0 via `flags |= 0x01u` preserves all upper metadata bits (`0xFE`). -/
theorem flags_preserves_upper_metadata (flags : UInt8) :
    (flags ||| 1) &&& 0xFE = flags &&& 0xFE := by
  apply UInt8.eq_of_toBitVec_eq
  simp only [UInt8.toBitVec_and, UInt8.toBitVec_or]
  bv_decide

end OctulipCore.HardenedCodec
