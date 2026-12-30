/-!
# OctulipCore.LicenseV2
Formalizes `security/license_manager.hpp` and `security/ed25519_v2.hpp`:
1. `OCTU2.<43>.<86>` unpadded RFC 4648 §5 base64url token length (136 chars), delimiter
   positions, alphabet restrictions, and canonical trailing-bit constraints.
2. `PayloadV2::deserialize` canonical validation (`magic = "OCT2"`, `version = 2`,
   `tier ∈ {1, 2, 3}`, and `expires_unix_s = 0 ∨ expires_unix_s ≥ issued_unix_s`).
3. Expiry boundary (`now ≤ expires` or `expires = 0` valid; `now > expires` with `expires ≠ 0`
   rejected) and end-to-end `verifyLicenseV2At` soundness.
-/

namespace OctulipCore.LicenseV2

-- ============================================================================
-- RFC 4648 §5 Unpadded Base64url & `OCTU2.<43>.<86>` Token Structure
-- ============================================================================

def b64urlEncodedLen (byteLen : Nat) : Nat :=
  (byteLen * 4 + 2) / 3

def kPayloadBytes : Nat := 32
def kSigBytes : Nat := 64
def kPayloadB64Len : Nat := b64urlEncodedLen kPayloadBytes
def kSigB64Len : Nat := b64urlEncodedLen kSigBytes
def kPrefix : String := "OCTU2."
def kExpectedTokenLen : Nat := kPrefix.length + kPayloadB64Len + 1 + kSigB64Len

theorem payload_b64_len_eq_43 : kPayloadB64Len = 43 := by decide
theorem sig_b64_len_eq_86 : kSigB64Len = 86 := by decide
theorem expected_token_len_eq_136 : kExpectedTokenLen = 136 := by decide

theorem payload_b64_capacity_bits : kPayloadB64Len * 6 = kPayloadBytes * 8 + 2 := by decide
theorem sig_b64_capacity_bits : kSigB64Len * 6 = kSigBytes * 8 + 4 := by decide

/-- Maps an unpadded RFC 4648 §5 base64url character to its 6-bit value `0..63`. -/
def b64urlVal (c : Char) : Option Nat :=
  let n := c.toNat
  if 'A'.toNat ≤ n && n ≤ 'Z'.toNat then some (n - 'A'.toNat)
  else if 'a'.toNat ≤ n && n ≤ 'z'.toNat then some (n - 'a'.toNat + 26)
  else if '0'.toNat ≤ n && n ≤ '9'.toNat then some (n - '0'.toNat + 52)
  else if c == '-' then some 62
  else if c == '_' then some 63
  else none

theorem b64url_rejects_padding_and_std_chars :
    b64urlVal '=' = none ∧ b64urlVal '+' = none ∧ b64urlVal '/' = none := by
  decide

/-- Canonical zero-unused-trailing-bits check matching `ed25519::base64url_decode_exact`. -/
def hasValidTrailingBits (chars : List Char) (byteLen : Nat) : Bool :=
  match chars.getLast? with
  | none => byteLen == 0
  | some last =>
    match b64urlVal last with
    | none => false
    | some v =>
      if byteLen % 3 == 2 then v % 4 == 0
      else if byteLen % 3 == 1 then v % 16 == 0
      else true

/-- Exact-length, unpadded, canonical base64url validator for `byteLen` decoded bytes. -/
def validB64urlExact (chars : List Char) (byteLen : Nat) : Bool :=
  chars.length == b64urlEncodedLen byteLen &&
  chars.all (fun c ↦ (b64urlVal c).isSome) &&
  hasValidTrailingBits chars byteLen

/-- Canonical `OCTU2.<43>.<86>` token structure check matching `LicenseManager::verify_full_at`. -/
def validTokenV2Structure (token : String) : Bool :=
  let cs := token.toList
  cs.length == kExpectedTokenLen &&
  cs.take 6 == kPrefix.toList &&
  (cs.drop 49).head? == some '.' &&
  validB64urlExact ((cs.drop 6).take kPayloadB64Len) kPayloadBytes &&
  validB64urlExact (cs.drop 50) kSigBytes

theorem valid_token_v2_bounds (token : String) (hvalid : validTokenV2Structure token = true) :
    let cs := token.toList
    cs.length = 136 ∧
    cs.take 6 = kPrefix.toList ∧
    ((cs.drop 6).take 43).length = 43 ∧
    (cs.drop 49).head? = some '.' ∧
    (cs.drop 50).length = 86 ∧
    (∀ c ∈ (cs.drop 6).take 43, (b64urlVal c).isSome = true) ∧
    (∀ c ∈ cs.drop 50, (b64urlVal c).isSome = true) := by
  unfold validTokenV2Structure at hvalid
  simp only [Bool.and_eq_true, beq_iff_eq] at hvalid
  rcases hvalid with ⟨⟨⟨⟨hlen, hpref⟩, hdot⟩, hpay⟩, hsig⟩
  have hlen136 : token.toList.length = 136 := by
    simpa [expected_token_len_eq_136] using hlen
  unfold validB64urlExact at hpay hsig
  simp only [Bool.and_eq_true, beq_iff_eq, List.all_eq_true] at hpay hsig
  rcases hpay with ⟨⟨hpayLen, hpayChars⟩, _⟩
  rcases hsig with ⟨⟨hsigLen, hsigChars⟩, _⟩
  refine ⟨hlen136, hpref, ?_, hdot, ?_, hpayChars, hsigChars⟩
  · simpa [kPayloadB64Len, b64urlEncodedLen, kPayloadBytes] using hpayLen
  · simpa [kSigB64Len, b64urlEncodedLen, kSigBytes] using hsigLen

theorem noncanonical_payload_trailing_bits_rejected (chars : List Char) (last : Char) (v : Nat)
    (hlast : chars.getLast? = some last) (hval : b64urlVal last = some v) (hbad : v % 4 ≠ 0) :
    validB64urlExact chars kPayloadBytes = false := by
  unfold validB64urlExact hasValidTrailingBits
  simp [hlast, hval, kPayloadBytes, hbad]

theorem noncanonical_sig_trailing_bits_rejected (chars : List Char) (last : Char) (v : Nat)
    (hlast : chars.getLast? = some last) (hval : b64urlVal last = some v) (hbad : v % 16 ≠ 0) :
    validB64urlExact chars kSigBytes = false := by
  unfold validB64urlExact hasValidTrailingBits
  simp [hlast, hval, kSigBytes, hbad]

theorem legacy_token_prefix_rejected (token : String)
    (hbad : token.toList.length ≠ 136 ∨ token.toList.take 6 ≠ kPrefix.toList) :
    validTokenV2Structure token = false := by
  unfold validTokenV2Structure
  rcases hbad with hlen | hpref
  · have hne : (token.toList.length == kExpectedTokenLen) = false := by
      simp [expected_token_len_eq_136, hlen]
    simp [hne]
  · have hne : (token.toList.take 6 == kPrefix.toList) = false := by
      simp [hpref]
    simp [hne]

theorem test_legacy_key_rejected_by_v2_structure :
    validTokenV2Structure "OCTU-LIP-TEST-0001-0002-0003-0004" = false := by
  decide

-- ============================================================================
-- PayloadV2 Canonical Validation & Expiry Boundary
-- ============================================================================

inductive Tier where
  | indie
  | jam
  | team
  deriving DecidableEq, Repr

def tierFromNat : Nat → Option Tier
  | 1 => some .indie
  | 2 => some .jam
  | 3 => some .team
  | _ => none

structure PayloadV2 where
  magic0 : UInt8
  magic1 : UInt8
  magic2 : UInt8
  magic3 : UInt8
  version : Nat
  tier : Nat
  flags : Nat
  issuedUnixS : Nat
  expiresUnixS : Nat
  nonce : Nat
  deriving DecidableEq, Repr

def validMagic (p : PayloadV2) : Bool :=
  p.magic0 == 0x4F && p.magic1 == 0x43 && p.magic2 == 0x54 && p.magic3 == 0x32

def PayloadV2.isCanonical (p : PayloadV2) : Prop :=
  validMagic p = true ∧
  p.version = 2 ∧
  (p.tier = 1 ∨ p.tier = 2 ∨ p.tier = 3) ∧
  (p.expiresUnixS = 0 ∨ p.expiresUnixS ≥ p.issuedUnixS)

/-- Models `LicenseManager::PayloadV2::deserialize`. -/
def deserializePayloadV2 (p : PayloadV2) : Option PayloadV2 :=
  if !validMagic p then none
  else if p.version != 2 then none
  else if p.tier < 1 || p.tier > 3 then none
  else if p.expiresUnixS != 0 && p.expiresUnixS < p.issuedUnixS then none
  else some p

/-- Models `parsed.expires_unix_s != 0 && now_unix_s > parsed.expires_unix_s`. -/
def isExpired (expiresUnixS nowUnixS : Nat) : Bool :=
  expiresUnixS != 0 && nowUnixS > expiresUnixS

/-- Models `LicenseManager::verify_full_at` over token syntax, payload validation,
    expiry boundary, and Ed25519 signature verification (`sigValid`). -/
def verifyLicenseV2At (token : String) (p : PayloadV2) (sigValid : Bool) (nowUnixS : Nat) :
    Option Tier :=
  if !validTokenV2Structure token then none
  else
    match deserializePayloadV2 p with
    | none => none
    | some parsed =>
      if isExpired parsed.expiresUnixS nowUnixS then none
      else if !sigValid then none
      else tierFromNat parsed.tier

theorem deserialize_valid_iff_canonical (p : PayloadV2) :
    deserializePayloadV2 p = some p ↔ p.isCanonical := by
  unfold deserializePayloadV2 PayloadV2.isCanonical
  constructor
  · intro h
    split at h
    · cases h
    · split at h
      · cases h
      · split at h
        · cases h
        · split at h
          · cases h
          · rename_i hmag hver htier hexp
            simp only [Bool.not_eq_true', Bool.not_eq_false] at hmag
            simp only [bne_iff_ne, ne_eq] at hver
            simp only [Bool.or_eq_true, decide_eq_true_eq] at htier
            simp only [Bool.and_eq_true, bne_iff_ne, ne_eq, decide_eq_true_eq] at hexp
            exact ⟨hmag, by omega, by omega, by omega⟩
  · intro h
    rcases h with ⟨hm, hv, htier, hexp⟩
    have heb : (p.expiresUnixS != 0 && p.expiresUnixS < p.issuedUnixS) = false := by
      rcases hexp with h0 | hge
      · simp [h0]
      · have hnlt : ¬ (p.expiresUnixS < p.issuedUnixS) := by omega
        simp [hnlt]
    rcases htier with h1 | h2 | h3
    · simp [hm, hv, h1, heb]
    · simp [hm, hv, h2, heb]
    · simp [hm, hv, h3, heb]

theorem deserialize_rejects_bad_version (p : PayloadV2) (hver : p.version ≠ 2) :
    deserializePayloadV2 p = none := by
  unfold deserializePayloadV2
  split
  · rfl
  · have hvb : (p.version != 2) = true := by simp [hver]
    simp [hvb]

theorem deserialize_rejects_bad_tier (p : PayloadV2) (htier : p.tier = 0 ∨ p.tier > 3) :
    deserializePayloadV2 p = none := by
  unfold deserializePayloadV2
  split
  · rfl
  · split
    · rfl
    · split
      · rfl
      · rename_i hnot
        exfalso
        apply hnot
        simp only [Bool.or_eq_true, decide_eq_true_eq]
        omega

theorem deserialize_rejects_expires_before_issued (p : PayloadV2)
    (hnz : p.expiresUnixS ≠ 0) (hlt : p.expiresUnixS < p.issuedUnixS) :
    deserializePayloadV2 p = none := by
  unfold deserializePayloadV2
  split
  · rfl
  · split
    · rfl
    · split
      · rfl
      · have heb : (p.expiresUnixS != 0 && p.expiresUnixS < p.issuedUnixS) = true := by
          simp [hnz, hlt]
        simp [heb]

theorem perpetual_license_never_expires (nowUnixS : Nat) :
    isExpired 0 nowUnixS = false := by
  simp [isExpired]

theorem expiry_boundary_valid_at_or_before (expiresUnixS nowUnixS : Nat)
    (hle : nowUnixS ≤ expiresUnixS) :
    isExpired expiresUnixS nowUnixS = false := by
  unfold isExpired
  have hngt : ¬ (nowUnixS > expiresUnixS) := by omega
  simp [hngt]

theorem expiry_boundary_rejected_strictly_after (token : String) (p : PayloadV2)
    (sigValid : Bool) (nowUnixS : Nat)
    (hnz : p.expiresUnixS ≠ 0) (hgt : nowUnixS > p.expiresUnixS) :
    isExpired p.expiresUnixS nowUnixS = true ∧
    verifyLicenseV2At token p sigValid nowUnixS = none := by
  have hexp : isExpired p.expiresUnixS nowUnixS = true := by
    unfold isExpired
    simp [hnz, hgt]
  refine ⟨hexp, ?_⟩
  unfold verifyLicenseV2At
  split
  · rfl
  · cases hdes : deserializePayloadV2 p
    · rfl
    · rename_i parsed
      have hpeq : parsed = p := by
        unfold deserializePayloadV2 at hdes
        split at hdes
        · cases hdes
        · split at hdes
          · cases hdes
          · split at hdes
            · cases hdes
            · split at hdes
              · cases hdes
              · cases hdes; rfl
      subst hpeq
      simp [hexp]

theorem expiry_boundary_exact_equality_valid (token : String) (p : PayloadV2)
    (htok : validTokenV2Structure token = true)
    (hcanon : p.isCanonical) :
    (verifyLicenseV2At token p true p.expiresUnixS).isSome = true := by
  have hdes : deserializePayloadV2 p = some p := (deserialize_valid_iff_canonical p).2 hcanon
  have hexp : isExpired p.expiresUnixS p.expiresUnixS = false :=
    expiry_boundary_valid_at_or_before p.expiresUnixS p.expiresUnixS (Nat.le_refl _)
  unfold verifyLicenseV2At
  simp only [htok, Bool.not_true, Bool.false_eq_true, ↓reduceIte, hdes, hexp]
  rcases hcanon with ⟨_, _, htier, _⟩
  rcases htier with h1 | h2 | h3
  · simp [h1, tierFromNat]
  · simp [h2, tierFromNat]
  · simp [h3, tierFromNat]

theorem verify_license_v2_sound (token : String) (p : PayloadV2)
    (sigValid : Bool) (nowUnixS : Nat) (tier : Tier)
    (hok : verifyLicenseV2At token p sigValid nowUnixS = some tier) :
    validTokenV2Structure token = true ∧
    p.isCanonical ∧
    (p.expiresUnixS = 0 ∨ nowUnixS ≤ p.expiresUnixS) ∧
    sigValid = true ∧
    tierFromNat p.tier = some tier := by
  unfold verifyLicenseV2At at hok
  by_cases htok : validTokenV2Structure token = true
  · simp only [htok, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hok
    cases hdes : deserializePayloadV2 p <;> rw [hdes] at hok
    · cases hok
    · rename_i parsed
      have hpeq : parsed = p := by
        unfold deserializePayloadV2 at hdes
        split at hdes
        · cases hdes
        · split at hdes
          · cases hdes
          · split at hdes
            · cases hdes
            · split at hdes
              · cases hdes
              · cases hdes; rfl
      subst parsed
      have hcanon : p.isCanonical := (deserialize_valid_iff_canonical p).1 hdes
      dsimp at hok
      by_cases hexp : isExpired p.expiresUnixS nowUnixS = true
      · simp [hexp] at hok
      · have hexpF : isExpired p.expiresUnixS nowUnixS = false := by
          cases h : isExpired p.expiresUnixS nowUnixS
          · rfl
          · exact False.elim (hexp h)
        simp only [hexpF, Bool.false_eq_true, ↓reduceIte] at hok
        by_cases hsig : sigValid = true
        · simp only [hsig, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hok
          unfold isExpired at hexpF
          have hbound : p.expiresUnixS = 0 ∨ nowUnixS ≤ p.expiresUnixS := by
            by_cases h0 : p.expiresUnixS = 0
            · left; exact h0
            · right
              have hne : (p.expiresUnixS != 0) = true := by simp [h0]
              simp only [hne, Bool.true_and, decide_eq_false_iff_not] at hexpF
              omega
          exact ⟨htok, hcanon, hbound, hsig, hok⟩
        · have hsigF : sigValid = false := by
            cases h : sigValid
            · rfl
            · exact False.elim (hsig h)
          simp [hsigF] at hok
  · have htokF : validTokenV2Structure token = false := by
      cases h : validTokenV2Structure token
      · rfl
      · exact False.elim (htok h)
    simp [htokF] at hok

end OctulipCore.LicenseV2
