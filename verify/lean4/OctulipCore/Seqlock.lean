/-!
# OctulipCore.Seqlock
Formalizes the 1W-NR even/odd version protocol in `include/telemetry/seqlock.hpp`
specialized to the 56-byte (7 × `uint64_t`) `OctulipTelemetrySnapshot`:
1. Full `publish` advances even `seq` strictly to even `seq + 2` and tags all 7 words with `seq + 2`.
2. Any odd `seq` immediately rejects `tryRead` (`none`).
3. If a read observes matching even versions `s1 = s2` under monotone `seq`, every word loaded
   during the window shares the exact same snapshot version `s1` (zero torn reads).
-/

namespace OctulipCore.Seqlock

abbrev WordIdx := Fin 7

structure SeqlockState where
  seq : Nat
  words : WordIdx → UInt64
  wordVersions : WordIdx → Nat

def EvenConsistent (s : SeqlockState) : Prop :=
  s.seq % 2 = 0 → ∀ i : WordIdx, s.wordVersions i = s.seq

def OddInProgress (s : SeqlockState) : Prop :=
  s.seq % 2 = 1 → ∀ i : WordIdx, s.wordVersions i = s.seq - 1 ∨ s.wordVersions i = s.seq + 1

def WellFormed (s : SeqlockState) : Prop :=
  EvenConsistent s ∧ OddInProgress s

/-- Step 1 of `publish()`: mark write-in-progress with odd version `s + 1`. -/
def publishBegin (s : SeqlockState) : SeqlockState :=
  { s with seq := s.seq + 1 }

/-- Step 2 of `publish()`: update word `i` while `seq` is odd, stamping version `seq + 1`. -/
def writeWord (s : SeqlockState) (i : WordIdx) (v : UInt64) : SeqlockState :=
  if s.seq % 2 = 1 then
    { s with
      words := fun k => if k = i then v else s.words k
      wordVersions := fun k => if k = i then s.seq + 1 else s.wordVersions k }
  else
    s

/-- Complete atomic payload write for all 7 words during an odd write window. -/
def writeAllWords (s : SeqlockState) (payload : WordIdx → UInt64) : SeqlockState :=
  if s.seq % 2 = 1 then
    { s with
      words := payload
      wordVersions := fun _ => s.seq + 1 }
  else
    s

/-- Step 3 of `publish()`: release-store even version `seq + 1` once all 7 words are written. -/
def publishEnd (s : SeqlockState) : SeqlockState :=
  if s.seq % 2 = 1 then
    { s with seq := s.seq + 1 }
  else
    s

def publishFull (s : SeqlockState) (payload : WordIdx → UInt64) : SeqlockState :=
  publishEnd (writeAllWords (publishBegin s) payload)

/-- Single-attempt non-blocking `try_read()` check given pre/post sequence reads. -/
def tryRead (s1 s2 : Nat) (loaded : WordIdx → UInt64) : Option (WordIdx → UInt64) :=
  if s1 % 2 = 1 then
    none
  else if s1 = s2 then
    some loaded
  else
    none

theorem publish_begin_preserves_wf (s : SeqlockState) (heven : s.seq % 2 = 0) (hwf : WellFormed s) :
    WellFormed (publishBegin s) := by
  refine ⟨?_, ?_⟩
  · intro hodd
    dsimp [publishBegin] at hodd
    omega
  · intro _ i
    dsimp [publishBegin]
    have hi := hwf.1 heven i
    left
    omega

theorem publish_full_preserves_even_and_monotonic (s : SeqlockState) (payload : WordIdx → UInt64)
    (heven : s.seq % 2 = 0) :
    let s' := publishFull s payload
    s'.seq = s.seq + 2 ∧
    s'.seq % 2 = 0 ∧
    s.seq < s'.seq ∧
    (∀ i : WordIdx, s'.wordVersions i = s'.seq) ∧
    WellFormed s' := by
  have hodd : (s.seq + 1) % 2 = 1 := by omega
  have hs' : publishFull s payload =
      { seq := s.seq + 2, words := payload, wordVersions := fun _ => s.seq + 2 } := by
    unfold publishFull publishBegin writeAllWords publishEnd
    simp [hodd]
  dsimp
  rw [hs']
  dsimp
  refine ⟨rfl, by omega, by omega, fun _ => rfl, ?_, ?_⟩
  · intro _ _
    rfl
  · intro hbad
    dsimp at hbad
    omega

theorem odd_seq_rejects_try_read (s1 s2 : Nat) (loaded : WordIdx → UInt64) (hodd : s1 % 2 = 1) :
    tryRead s1 s2 loaded = none := by
  unfold tryRead
  simp [hodd]

/-- Zero torn reads: if `tryRead` accepts `(s1, s2)` under monotone `seq` across all 7 word loads,
    then the sequence number remained equal to the even value `s1` at every load instant,
    so every word carries the identical snapshot version `s1`. -/
theorem try_read_consistent_snapshot
    (s1 s2 : Nat)
    (loaded : WordIdx → UInt64)
    (out : WordIdx → UInt64)
    (seqAt : WordIdx → SeqlockState)
    (hacc : tryRead s1 s2 loaded = some out)
    (hmono : ∀ i : WordIdx, s1 ≤ (seqAt i).seq ∧ (seqAt i).seq ≤ s2)
    (hwf : ∀ i : WordIdx, WellFormed (seqAt i)) :
    ∀ i : WordIdx, (seqAt i).wordVersions i = s1 := by
  unfold tryRead at hacc
  split at hacc
  · cases hacc
  · rename_i hnotodd
    split at hacc
    · rename_i heq
      intro i
      have hb := hmono i
      have hseq : (seqAt i).seq = s1 := by omega
      have heven : (seqAt i).seq % 2 = 0 := by omega
      have hv := (hwf i).1 heven i
      rw [hv, hseq]
    · cases hacc

end OctulipCore.Seqlock
