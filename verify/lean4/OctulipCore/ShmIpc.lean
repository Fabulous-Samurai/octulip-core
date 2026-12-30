/-!
# OctulipCore.ShmIpc
Formalizes cross-process shared-memory IPC contracts (`include/ipc/shm_arena.hpp`,
`include/ipc/shm_spsc_channel.hpp`, `include/ipc/shm_seqlock_channel.hpp`):
1. `attachHeader` strictly rejects any `layoutHash` mismatch or unready header.
2. Index-based slot offset addressing (`headerBytes + (idx % cap) * slotBytes`)
   never escapes the mapped payload bounds.
3. SPSC ring occupancy invariant (`tail ≤ head ∧ head - tail ≤ cap`) is preserved
   across both `push` and `pop`.
4. `ShmSeqlockChannel::kLayoutHash` domain separation rejects mismatched payload layouts
   and channel types (`OCTULIP_SHM_SEQLOCK_V1` vs `OCTULIP_SHM_SPSC_V1`).
5. `ShmMode.attachReadOnly` enforces an invariant preventing frame publishing or header mutation.
6. `isOwnerAlive` models clock-skew-safe heartbeat staleness (`hb ≠ 0 ∧ (now < hb ∨ now - hb ≤ maxStale)`).
-/

namespace OctulipCore.ShmIpc

structure ShmHeader where
  magic : Nat
  version : Nat
  payloadBytes : Nat
  layoutHash : Nat
  ready : Bool
  deriving DecidableEq, Repr

def attachHeader (expectedMagic expectedVer reqBytes expectedHash : Nat) (h : ShmHeader) :
    Option ShmHeader :=
  if h.magic = expectedMagic && h.version = expectedVer &&
     h.payloadBytes ≥ reqBytes && h.layoutHash = expectedHash && h.ready then
    some h
  else
    none

/-- Mismatched `layoutHash` is unconditionally rejected on attach. -/
theorem attach_rejects_layout_mismatch (magic ver req hash : Nat) (h : ShmHeader)
    (hne : h.layoutHash ≠ hash) :
    attachHeader magic ver req hash h = none := by
  unfold attachHeader
  simp [hne]

/-- Uninitialized (`ready = false`) shared-memory headers are unconditionally rejected. -/
theorem attach_rejects_unready (magic ver req hash : Nat) (h : ShmHeader)
    (hnot : h.ready = false) :
    attachHeader magic ver req hash h = none := by
  unfold attachHeader
  simp [hnot]

/-- Slot offset addressing stays strictly within mapped `[headerBytes, headerBytes + cap * slotBytes]`. -/
theorem shm_slot_offset_in_bounds (headerBytes cap slotBytes idx : Nat) (hcap : cap > 0) :
    headerBytes + ((idx % cap) + 1) * slotBytes ≤ headerBytes + cap * slotBytes := by
  have hmod : idx % cap < cap := Nat.mod_lt idx hcap
  have hle : idx % cap + 1 ≤ cap := Nat.succ_le_of_lt hmod
  have hmul : (idx % cap + 1) * slotBytes ≤ cap * slotBytes := Nat.mul_le_mul_right slotBytes hle
  omega

/-- Valid `push` and `pop` transitions preserve the bounded SPSC occupancy invariant. -/
theorem shm_spsc_count_bounded (head tail cap : Nat)
    (hlo : tail ≤ head) (hhi : head - tail ≤ cap) :
    (head - tail < cap → tail ≤ head + 1 ∧ (head + 1) - tail ≤ cap) ∧
    (tail < head → tail + 1 ≤ head ∧ head - (tail + 1) ≤ cap) := by
  constructor
  · intro hfree; omega
  · intro hnonempty; omega

-- ============================================================================
-- ShmSeqlockChannel Layout Hash, AttachReadOnly Invariant & Heartbeat Staleness
-- ============================================================================

/-- Single byte step of FNV-1a64 (`((h ^^^ (b % 256)) * 0x100000001b3) mod 2^64`). -/
def fnv1a64Byte (h b : Nat) : Nat :=
  ((Nat.xor h (b % 256)) * 0x100000001b3) % (2 ^ 64)

/-- 64-bit little-endian integer mix matching `octulip::ipc::fnv1a64_mix`. -/
def fnv1a64Mix (h v : Nat) : Nat :=
  let h0 := fnv1a64Byte h v
  let h1 := fnv1a64Byte h0 (v / 2 ^ 8)
  let h2 := fnv1a64Byte h1 (v / 2 ^ 16)
  let h3 := fnv1a64Byte h2 (v / 2 ^ 24)
  let h4 := fnv1a64Byte h3 (v / 2 ^ 32)
  let h5 := fnv1a64Byte h4 (v / 2 ^ 40)
  let h6 := fnv1a64Byte h5 (v / 2 ^ 48)
  fnv1a64Byte h6 (v / 2 ^ 56)

/-- ASCII string FNV-1a64 matching `octulip::ipc::fnv1a64_str`. -/
def fnv1a64Str (s : String) (seed : Nat := 0xcbf29ce484222325) : Nat :=
  s.toList.foldl (fun acc c ↦ fnv1a64Byte acc c.toNat) seed

/-- Exact `ShmSeqlockChannel<T>::kLayoutHash` derivation from domain tag, `sizeof(T)`,
    `alignof(T)`, and `sizeof(Seqlock<T>)`. -/
def seqlockLayoutHash (sizeT alignT sizeLock : Nat) : Nat :=
  fnv1a64Mix
    (fnv1a64Mix
      (fnv1a64Mix (fnv1a64Str "OCTULIP_SHM_SEQLOCK_V1") sizeT)
      alignT)
    sizeLock

/-- Domain separation across channel families (`OCTULIP_SHM_SEQLOCK_V1` vs `OCTULIP_SHM_SPSC_V1`). -/
theorem channel_domain_tag_separated :
    fnv1a64Str "OCTULIP_SHM_SEQLOCK_V1" ≠ fnv1a64Str "OCTULIP_SHM_SPSC_V1" := by
  decide

/-- Concrete telemetry layout separation (e.g. 56B `OctulipTelemetrySnapshot` vs 64B payload,
    or mismatched `alignof(T)` / `sizeof(Seqlock<T>)`). -/
theorem seqlock_layout_hash_separates_concrete_layouts :
    seqlockLayoutHash 56 8 64 ≠ seqlockLayoutHash 64 8 72 ∧
    seqlockLayoutHash 56 8 64 ≠ seqlockLayoutHash 56 16 64 ∧
    seqlockLayoutHash 56 8 64 ≠ seqlockLayoutHash 56 8 128 := by
  decide

/-- Generic `ShmSeqlockChannel` domain separation: any header created under `hash1` is
    unconditionally rejected when attached by a channel expecting `hash2 ≠ hash1`. -/
theorem seqlock_layout_hash_domain_separation
    (magic ver _req1 req2 hash1 hash2 : Nat) (h : ShmHeader)
    (hcreated : h.layoutHash = hash1)
    (hsep : hash1 ≠ hash2) :
    attachHeader magic ver req2 hash2 h = none := by
  apply attach_rejects_layout_mismatch
  rw [hcreated]
  exact hsep

/-- Cross-process shared-memory mapping mode (`octulip::ipc::ShmMode`). -/
inductive ShmMode where
  | ownerCreate
  | attachReadWrite
  | attachReadOnly
  deriving DecidableEq, Repr

/-- Models `ShmArena` + `ShmSeqlockChannel` runtime state. -/
structure ShmArenaState where
  isOpen : Bool
  mode : ShmMode
  header : ShmHeader
  heartbeatNs : Nat
  payload : Nat
  deriving DecidableEq, Repr

/-- Models `ShmArena::payload_data()`: returns `none` whenever `mode == attachReadOnly`. -/
def payloadDataMut (a : ShmArenaState) : Option Nat :=
  if a.isOpen && a.mode != .attachReadOnly then some a.payload else none

/-- Models `ShmSeqlockChannel::attach_readonly(name)` backed by `ShmArena::open(..., AttachReadOnly)`. -/
def attachReadOnly (expectedMagic expectedVer reqBytes expectedHash : Nat)
    (h : ShmHeader) (hb payload : Nat) : Option ShmArenaState :=
  match attachHeader expectedMagic expectedVer reqBytes expectedHash h with
  | some hdr =>
    some { isOpen := true, mode := .attachReadOnly, header := hdr, heartbeatNs := hb, payload := payload }
  | none => none

/-- Models `ShmSeqlockChannel::publish(value)` guarded by `is_open && !is_readonly()`. -/
def publishFrame (a : ShmArenaState) (newPayload : Nat) : ShmArenaState × Bool :=
  if a.isOpen && a.mode != .attachReadOnly then
    ({ a with payload := newPayload }, true)
  else
    (a, false)

/-- Models `ShmArena::mark_ready()`: no-op unless `isOpen && mode == .ownerCreate`. -/
def markReady (a : ShmArenaState) : ShmArenaState :=
  if a.isOpen && a.mode == .ownerCreate then
    { a with header := { a.header with ready := true } }
  else
    a

/-- Models `ShmArena::touch_heartbeat(now_ns)`: no-op unless `isOpen && mode == .ownerCreate`. -/
def touchHeartbeat (a : ShmArenaState) (nowNs : Nat) : ShmArenaState :=
  if a.isOpen && a.mode == .ownerCreate then
    { a with heartbeatNs := nowNs }
  else
    a

/-- Attaching read-only always yields `.attachReadOnly` and disables mutable payload access. -/
theorem attach_readonly_disables_mutable_payload
    (magic ver req hash : Nat) (h : ShmHeader) (hb payload : Nat) (a : ShmArenaState)
    (hatt : attachReadOnly magic ver req hash h hb payload = some a) :
    a.mode = .attachReadOnly ∧ payloadDataMut a = none := by
  unfold attachReadOnly at hatt
  cases hres : attachHeader magic ver req hash h <;> rw [hres] at hatt
  · cases hatt
  · cases hatt
    simp [payloadDataMut]

/-- `AttachReadOnly` invariant: a read-only subscriber can never publish/write frames. -/
theorem attach_readonly_cannot_publish (a : ShmArenaState) (newPayload : Nat)
    (hro : a.mode = .attachReadOnly) :
    publishFrame a newPayload = (a, false) := by
  unfold publishFrame
  simp [hro]

/-- `AttachReadOnly` invariant: a read-only subscriber can never mutate `ready` or `heartbeatNs`. -/
theorem attach_readonly_cannot_mutate_header (a : ShmArenaState) (nowNs : Nat)
    (hro : a.mode = .attachReadOnly) :
    markReady a = a ∧ touchHeartbeat a nowNs = a := by
  unfold markReady touchHeartbeat
  simp [hro]

/-- Models `ShmArena::is_owner_alive(now_ns, max_stale_ns)`. -/
def isOwnerAlive (isOpen : Bool) (hbNs nowNs maxStaleNs : Nat) : Bool :=
  isOpen && hbNs != 0 && (nowNs < hbNs || nowNs - hbNs ≤ maxStaleNs)

theorem is_owner_alive_false_when_closed (hbNs nowNs maxStaleNs : Nat) :
    isOwnerAlive false hbNs nowNs maxStaleNs = false := by
  simp [isOwnerAlive]

theorem is_owner_alive_false_when_zero_hb (isOpen : Bool) (nowNs maxStaleNs : Nat) :
    isOwnerAlive isOpen 0 nowNs maxStaleNs = false := by
  simp [isOwnerAlive]

/-- Small cross-process clock skew (`nowNs < hbNs`) is tolerated without underflow. -/
theorem is_owner_alive_clock_skew_safe (hbNs nowNs maxStaleNs : Nat)
    (hpos : hbNs > 0) (hskew : nowNs < hbNs) :
    isOwnerAlive true hbNs nowNs maxStaleNs = true := by
  unfold isOwnerAlive
  have hne : hbNs ≠ 0 := by omega
  simp [hne, hskew]

/-- Exact staleness boundary for `nowNs ≥ hbNs > 0`: alive iff `nowNs - hbNs ≤ maxStaleNs`. -/
theorem is_owner_alive_staleness_iff (hbNs nowNs maxStaleNs : Nat)
    (hpos : hbNs > 0) (hge : hbNs ≤ nowNs) :
    isOwnerAlive true hbNs nowNs maxStaleNs = true ↔ nowNs - hbNs ≤ maxStaleNs := by
  unfold isOwnerAlive
  have hne : hbNs ≠ 0 := by omega
  have hnlt : ¬ (nowNs < hbNs) := by omega
  simp [hne, hnlt]

/-- Stale heartbeat (`nowNs > hbNs + maxStaleNs`) is unconditionally rejected. -/
theorem is_owner_alive_rejects_stale (isOpen : Bool) (hbNs nowNs maxStaleNs : Nat)
    (hstale : nowNs > hbNs + maxStaleNs) :
    isOwnerAlive isOpen hbNs nowNs maxStaleNs = false := by
  unfold isOwnerAlive
  have hnlt : ¬ (nowNs < hbNs) := by omega
  have hngt : ¬ (nowNs - hbNs ≤ maxStaleNs) := by omega
  simp [hnlt, hngt]

/-- Owner `touchHeartbeat` with `nowNs > 0` makes `isOwnerAlive` true at `nowNs`. -/
theorem touch_heartbeat_establishes_alive (a : ShmArenaState) (nowNs maxStaleNs : Nat)
    (hopen : a.isOpen = true) (howner : a.mode = .ownerCreate) (hpos : nowNs > 0) :
    let a' := touchHeartbeat a nowNs
    isOwnerAlive a'.isOpen a'.heartbeatNs nowNs maxStaleNs = true := by
  unfold touchHeartbeat isOwnerAlive
  have hne : nowNs ≠ 0 := by omega
  simp [hopen, howner, hne]

end OctulipCore.ShmIpc
