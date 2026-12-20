import cavity_core

/-!
# softshell_focus — lean 4.35.0 specification for merkle-focus, anti-bitdrift header seal, and sensitive-ui guard

proves four invariants over `leanonme.cavity_core.unified_cavity`:
1. `merkle_match_keeps_n3a_sleep`: matching subtree merkle digests keep a quiescent
   subtree in `n3a = 0` (`vacuum` sleep) with `0` traversals and `0` dom writes, while
   incremental xor merkle propagation is an exact involution under `n2` rewind.
2. `header_drift_refused`: any drift in pinned `rule_lock`, `original_intent`, or
   `continuity` digests (or any single-bit flip in the resident seal tag) refuses the
   ui/agent state transition fail-closed.
3. `sensitive_guard_bounded_64`: the 64-bit capture-interlock bitmask tracks at most
   `64` owners with zero dynamic allocation, refuses any owner index `>= 64` fail-closed,
   and activates capture blocking whenever any valid owner holds the guard.
4. `softshell_focus_cavity_transition`: every verified softshell focus transition
   inhabits `leanonme.cavity_core.cavity_transition` over `unified_cavity` with exact
   two-sided invertibility and `0` exterior history bytes.
-/

namespace leanonme.softshell_focus

open leanonme.cavity_core
open leanonme.jolt_spec

/-! ## 1. domain_merkle + compiled_focus o(1) subtree invalidation -/

/-- resident subtree state tracked by softshell's compiled-focus wake hierarchy. -/
structure focus_subtree_state where
  root_digest : UInt64
  pinned_digest : UInt64
  trit : n3a_trit
  traversals : Nat
  dom_writes : Nat
  deriving DecidableEq, Repr

/-- incremental xor merkle update propagating a single leaf transition `(old_leaf -> new_leaf)`
    up an ancestor chain in o(depth) without scanning siblings or descendants. -/
def merkle_xor_delta (cur old_leaf new_leaf : UInt64) : UInt64 :=
  cur ^^^ (old_leaf ^^^ new_leaf)

/-- o(1) compiled-focus subtree check: matching digests on a sleeping subtree keep `n3a = 0`
    (`vacuum`) with `0` traversals and `0` dom writes; any digest drift wakes fail-closed. -/
def focus_verify_step (s : focus_subtree_state) : focus_subtree_state :=
  if s.trit == .vacuum && s.root_digest == s.pinned_digest then
    { s with trit := .vacuum, traversals := 0, dom_writes := 0 }
  else
    { s with trit := .trig_plus_delta, traversals := s.traversals + 1, dom_writes := s.dom_writes + 1 }

theorem merkle_xor_delta_noop (cur leaf : UInt64) :
    merkle_xor_delta cur leaf leaf = cur := by
  apply UInt64.eq_of_toBitVec_eq
  simp [merkle_xor_delta]

theorem merkle_xor_delta_involutory (cur old_leaf new_leaf : UInt64) :
    merkle_xor_delta (merkle_xor_delta cur old_leaf new_leaf) new_leaf old_leaf = cur := by
  apply UInt64.eq_of_toBitVec_eq
  simp only [merkle_xor_delta, UInt64.toBitVec_xor]
  have hcomm : new_leaf.toBitVec ^^^ old_leaf.toBitVec = old_leaf.toBitVec ^^^ new_leaf.toBitVec :=
    BitVec.xor_comm _ _
  rw [hcomm, BitVec.xor_assoc, BitVec.xor_self, BitVec.xor_zero]

theorem merkle_match_keeps_n3a_sleep (s : focus_subtree_state)
    (h_sleep : s.trit = .vacuum)
    (h_match : s.root_digest = s.pinned_digest) :
    (focus_verify_step s).trit = .vacuum ∧
    (focus_verify_step s).traversals = 0 ∧
    (focus_verify_step s).dom_writes = 0 := by
  simp [focus_verify_step, h_sleep, h_match]

theorem merkle_drift_wakes_fail_closed (s : focus_subtree_state)
    (h_drift : s.root_digest ≠ s.pinned_digest) :
    (focus_verify_step s).trit ≠ .vacuum := by
  have hbeq : (s.root_digest == s.pinned_digest) = false := beq_false_of_ne h_drift
  simp [focus_verify_step, hbeq]

/-! ## 2. sha-bit anti-bitdrift ui header seal -/

/-- pinned digest triple binding immutable rule-lock, original-intent, and continuity hashes. -/
structure header_digest_triple where
  rule_lock : UInt64
  original_intent : UInt64
  continuity : UInt64
  deriving DecidableEq, Repr

/-- resident ui header seal inside softshell's fixed slab. -/
structure sealed_ui_header where
  pinned : header_digest_triple
  seal_tag : UInt64
  active : Bool
  deriving DecidableEq, Repr

/-- pin a digest triple with its keyed seal digest. -/
def header_seal_fn (hash_fn : header_digest_triple → UInt64)
    (triple : header_digest_triple) : sealed_ui_header :=
  { pinned := triple, seal_tag := hash_fn triple, active := true }

/-- verify candidate digests and resident anti-bitdrift tag fail-closed. -/
def header_verify_fn (hash_fn : header_digest_triple → UInt64)
    (hdr : sealed_ui_header) (cand : header_digest_triple) : Bool :=
  hdr.active && (hdr.pinned == cand) && (hdr.seal_tag == hash_fn hdr.pinned)

/-- guarded cavity state transition that refuses any drifted header fail-closed. -/
def guarded_ui_transition (hash_fn : header_digest_triple → UInt64)
    (hdr : sealed_ui_header) (cand : header_digest_triple)
    (step : unified_cavity → unified_cavity) (c : unified_cavity) : Option unified_cavity :=
  if header_verify_fn hash_fn hdr cand then some (step c) else none

theorem header_drift_refused (hash_fn : header_digest_triple → UInt64)
    (pinned cand : header_digest_triple)
    (step : unified_cavity → unified_cavity) (c : unified_cavity)
    (h_drift : cand ≠ pinned) :
    header_verify_fn hash_fn (header_seal_fn hash_fn pinned) cand = false ∧
    guarded_ui_transition hash_fn (header_seal_fn hash_fn pinned) cand step c = none := by
  have hne : pinned ≠ cand := Ne.symm h_drift
  have hbeq : (pinned == cand) = false := beq_false_of_ne hne
  simp [header_verify_fn, header_seal_fn, guarded_ui_transition, hbeq]

theorem header_resident_bitflip_refused (hash_fn : header_digest_triple → UInt64)
    (pinned : header_digest_triple) (mask : UInt64)
    (step : unified_cavity → unified_cavity) (c : unified_cavity)
    (h_nz : mask ≠ 0) :
    let base := header_seal_fn hash_fn pinned
    let altered : sealed_ui_header := { base with seal_tag := base.seal_tag ^^^ mask }
    header_verify_fn hash_fn altered pinned = false ∧
    guarded_ui_transition hash_fn altered pinned step c = none := by
  intro base altered
  have h_ne : hash_fn pinned ^^^ mask ≠ hash_fn pinned := by
    intro h_eq
    apply h_nz
    apply UInt64.eq_of_toBitVec_eq
    have hbv : (hash_fn pinned).toBitVec ^^^ mask.toBitVec = (hash_fn pinned).toBitVec := by
      have h0 := congrArg UInt64.toBitVec h_eq
      simpa [UInt64.toBitVec_xor] using h0
    have h1 : (hash_fn pinned).toBitVec ^^^ ((hash_fn pinned).toBitVec ^^^ mask.toBitVec) =
        (hash_fn pinned).toBitVec ^^^ (hash_fn pinned).toBitVec :=
      congrArg (fun v => (hash_fn pinned).toBitVec ^^^ v) hbv
    rw [← BitVec.xor_assoc, BitVec.xor_self, BitVec.zero_xor] at h1
    exact h1
  simp [altered, header_verify_fn, guarded_ui_transition, base, header_seal_fn, h_ne]

/-! ## 3. bounded sensitive_ui_guard capture-interlock bitmask (<= 64 owners) -/

def sensitive_max_owners : Nat := 64

/-- fixed 64-owner bitmask + monotonic capture-token generation (zero dynamic allocation). -/
structure sensitive_guard_state where
  owner_mask : UInt64
  generation : UInt64
  deriving DecidableEq, Repr

def popcount_upto (mask : UInt64) : Nat → Nat
  | 0 => 0
  | n + 1 =>
    popcount_upto mask n + (if ((mask.toNat >>> n) &&& 1) == 1 then 1 else 0)

def popcount64 (mask : UInt64) : Nat :=
  popcount_upto mask sensitive_max_owners

def sensitive_owner_bit (owner : Nat) : UInt64 :=
  (1 : UInt64) <<< UInt64.ofNat owner

def sensitive_guard_acquire (g : sensitive_guard_state) (owner : Nat) :
    Option sensitive_guard_state :=
  if owner < sensitive_max_owners then
    some {
      owner_mask := g.owner_mask ||| sensitive_owner_bit owner
      generation := g.generation + 1
    }
  else
    none

def sensitive_guard_release (g : sensitive_guard_state) (owner : Nat) :
    Option sensitive_guard_state :=
  if owner < sensitive_max_owners then
    some { g with owner_mask := g.owner_mask &&& (~~~(sensitive_owner_bit owner)) }
  else
    none

def sensitive_guard_active (g : sensitive_guard_state) : Bool :=
  g.owner_mask != 0

private theorem popcount_upto_le (mask : UInt64) (n : Nat) :
    popcount_upto mask n ≤ n := by
  induction n with
  | zero => exact Nat.le_refl 0
  | succ k ih =>
    unfold popcount_upto
    split <;> omega

theorem sensitive_guard_bounded_64 (g : sensitive_guard_state) (overflow_owner : Nat)
    (h_overflow : sensitive_max_owners ≤ overflow_owner) :
    popcount64 g.owner_mask ≤ 64 ∧
    sensitive_guard_acquire g overflow_owner = none ∧
    sensitive_guard_release g overflow_owner = none := by
  have h_not_lt : ¬ (overflow_owner < sensitive_max_owners) := Nat.not_lt.mpr h_overflow
  refine ⟨popcount_upto_le g.owner_mask sensitive_max_owners, ?_, ?_⟩
  · simp [sensitive_guard_acquire, h_not_lt]
  · simp [sensitive_guard_release, h_not_lt]

theorem sensitive_guard_acquire_sets_active (g : sensitive_guard_state) (owner : Nat)
    (h_lt : owner < sensitive_max_owners) :
    ∃ g', sensitive_guard_acquire g owner = some g' ∧
      sensitive_guard_active g' = true ∧
      popcount64 g'.owner_mask ≤ 64 := by
  refine ⟨{ owner_mask := g.owner_mask ||| sensitive_owner_bit owner, generation := g.generation + 1 }, ?_, ?_, popcount_upto_le _ _⟩
  · simp [sensitive_guard_acquire, h_lt]
  · simp only [sensitive_guard_active, bne_iff_ne, ne_eq]
    intro h_zero
    have h_bv := congrArg (fun x => x.toBitVec.getLsbD owner) h_zero
    have h_lt64 : owner < 64 := h_lt
    have h_mod : owner % 64 = owner := Nat.mod_eq_of_lt h_lt64
    have h_bit : (sensitive_owner_bit owner).toBitVec.getLsbD owner = true := by
      simp [sensitive_owner_bit, UInt64.toBitVec_shiftLeft, h_lt64, h_mod]
    simp [UInt64.toBitVec_or, h_bit] at h_bv

/-! ## 4. reversible cavity transition binding over `leanonme.cavity_core.unified_cavity` -/

/-- identity `cavity_transition` on `unified_cavity` used both for `n3a = 0` merkle-match sleep
    and for fail-closed drifted-header refusal (`0` mutations, `0` exterior history bytes). -/
def sleep_or_refuse_cavity_transition : cavity_transition where
  fwd := id
  rev := id
  h_left_inv := fun _ => rfl
  h_right_inv := fun _ => rfl
  h_preserves_confinement := fun _ h => h

/-- construct the exact `cavity_transition` for softshell focus + header-seal gated steps. -/
def mk_softshell_focus_cavity_transition (focus_match header_ok : Bool)
    (dp dshell : pass_h_carrier) (dlight dphase : Int) (dgen : UInt64) :
    cavity_transition :=
  if focus_match = false ∧ header_ok = true then
    coupled_cavity_transition dp dshell dlight dphase dgen
  else
    sleep_or_refuse_cavity_transition

/-- theorem s4: every merkle-focus and header-seal gated softshell step inhabits
    `leanonme.cavity_core.cavity_transition` over `unified_cavity`, staying strictly
    identity on merkle-match sleep (`focus_match = true`) and on header drift
    (`header_ok = false`), and advancing reversibly on verified dirty wakes. -/
theorem softshell_focus_cavity_transition (focus_match header_ok : Bool)
    (dp dshell : pass_h_carrier) (dlight dphase : Int) (dgen : UInt64) :
    ∃ t : cavity_transition,
      (focus_match = true → ∀ s : unified_cavity, t.fwd s = s) ∧
      (header_ok = false → ∀ s : unified_cavity, t.fwd s = s) ∧
      (focus_match = false → header_ok = true →
        ∀ s : unified_cavity, t.fwd s = coupled_step_fwd dp dshell dlight dphase dgen s) := by
  refine ⟨mk_softshell_focus_cavity_transition focus_match header_ok dp dshell dlight dphase dgen, ?_, ?_, ?_⟩
  · intro hm s
    simp [mk_softshell_focus_cavity_transition, sleep_or_refuse_cavity_transition, hm]
  · intro hh s
    simp [mk_softshell_focus_cavity_transition, sleep_or_refuse_cavity_transition, hh]
  · intro hm hh s
    simp [mk_softshell_focus_cavity_transition, coupled_cavity_transition, hm, hh]

#print axioms merkle_xor_delta_noop
#print axioms merkle_xor_delta_involutory
#print axioms merkle_match_keeps_n3a_sleep
#print axioms merkle_drift_wakes_fail_closed
#print axioms header_drift_refused
#print axioms header_resident_bitflip_refused
#print axioms sensitive_guard_bounded_64
#print axioms sensitive_guard_acquire_sets_active
#print axioms softshell_focus_cavity_transition

end leanonme.softshell_focus
