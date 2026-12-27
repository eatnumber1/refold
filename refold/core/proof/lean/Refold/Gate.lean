-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/-!
The commit gate, for files of any length (refold/core/gate.h and gate.cc).

`GateCode.Facts` says what crux-llvm proves of the C++, check by check
(refold/core/proof/gate_proof.cc). Nothing else is assumed of `step` and `same`.
`compare` is the loop around them, written out from Compare in gate.cc. Proved:
if it answers `same`, the two objects have the same bytes; if they have, and no
read fails, it answers `same`; and it always ends.

By hand: that `Facts` says what gate_proof.cc checks, and that `compare` is what
Compare does.
-/
namespace Refold

/-- What 64 bits can count. -/
abbrev limit : Nat := 2 ^ 64

/-- An object that is read: a read of `count` bytes from `offset` may fail. -/
structure Object where
  size : Nat
  read : (offset count : Nat) → Option (List UInt8)

/-- `object` has the bytes `content`: a read that does not fail gives them. This
is the contract of `Bytes` (refold/core/bytes.h). -/
structure Object.Has (object : Object) (content : List UInt8) : Prop where
  size : object.size = content.length
  fits : content.length < limit
  read : ∀ offset count bytes, offset + count ≤ content.length →
    object.read offset count = some bytes →
    bytes = (content.drop offset).take count

/-- No read inside the object fails. -/
def Object.Sound (object : Object) : Prop :=
  ∀ offset count, offset + count ≤ object.size →
    (object.read offset count).isSome

structure GateState where
  compared : Nat
  same : Bool

/-- `Ghost` of gate_proof.cc. -/
structure GateGhost where
  k : Nat
  original : UInt8
  rebuilt : UInt8
  allEqual : Bool

/-- `Invariant` of gate_proof.cc. -/
def GateInvariant (gate : GateState) (ghost : GateGhost) : Prop :=
  (gate.same = false ∨ gate.compared ≤ ghost.k ∨
    ghost.original = ghost.rebuilt) ∧
  gate.same = ghost.allEqual

/-- The functions that the loop calls. -/
structure GateCode where
  start : GateState
  step : GateState → UInt8 → UInt8 → GateState
  same : GateState → (originalSize rebuiltSize : Nat) → Bool

/-- What crux-llvm shows of them; each field has the name of its check. -/
structure GateCode.Facts (code : GateCode) : Prop where
  base : ∀ ghost : GateGhost, ghost.k < limit → ghost.allEqual = true →
    GateInvariant code.start ghost
  sizes : ∀ gate ghost originalSize rebuiltSize,
    originalSize < limit → rebuiltSize < limit → ghost.k < limit →
    gate.compared ≤ originalSize → GateInvariant gate ghost →
    code.same gate originalSize rebuiltSize = true → originalSize = rebuiltSize
  bytes : ∀ gate ghost originalSize rebuiltSize,
    originalSize < limit → rebuiltSize < limit → ghost.k < limit →
    gate.compared ≤ originalSize → GateInvariant gate ghost →
    code.same gate originalSize rebuiltSize = true → ghost.k < originalSize →
    ghost.original = ghost.rebuilt
  soundDataRefused : ∀ gate ghost originalSize rebuiltSize,
    originalSize < limit → rebuiltSize < limit → ghost.k < limit →
    gate.compared ≤ originalSize → GateInvariant gate ghost →
    code.same gate originalSize rebuiltSize = false →
    originalSize ≠ rebuiltSize ∨ ghost.allEqual = false ∨
      gate.compared ≠ originalSize
  count : ∀ gate original rebuilt, gate.compared + 1 < limit →
    (code.step gate original rebuilt).compared = gate.compared + 1
  step : ∀ gate ghost original rebuilt, gate.compared + 1 < limit →
    ghost.k < limit → GateInvariant gate ghost →
    (gate.compared = ghost.k →
      original = ghost.original ∧ rebuilt = ghost.rebuilt) →
    GateInvariant (code.step gate original rebuilt)
      { ghost with allEqual := ghost.allEqual && original == rebuilt }

inductive Outcome where
  | same
  | differs
  | originalFailed
  | rebuiltFailed
  /-- Not an answer of the C++: the loop took more turns than it was given.
  `compare_ends` shows that this never happens. -/
  | outOfTurns
  deriving DecidableEq

/-- The steps for one block that was read from both. -/
def GateCode.feed (code : GateCode) (gate : GateState)
    (pairs : List (UInt8 × UInt8)) : GateState :=
  pairs.foldl (fun gate pair => code.step gate pair.1 pair.2) gate

def GateCode.finish (code : GateCode) (original rebuilt : Object)
    (gate : GateState) : Outcome :=
  if code.same gate original.size rebuilt.size then .same else .differs

/-- The loop of Compare, `turns` at most. -/
def GateCode.loop (code : GateCode) (half : Nat) (original rebuilt : Object) :
    (turns : Nat) → GateState → Outcome
  | 0, _ => .outOfTurns
  | turns + 1, gate =>
    if gate.same = true ∧ gate.compared < min original.size rebuilt.size then
      let count := min half (min original.size rebuilt.size - gate.compared)
      match original.read gate.compared count with
      | none => .originalFailed
      | some expected =>
        match rebuilt.read gate.compared count with
        | none => .rebuiltFailed
        | some found =>
          code.loop half original rebuilt turns
            (code.feed gate (expected.zip found))
    else code.finish original rebuilt gate

/-- Compare, with room for `half` bytes of each object. Without room there is an
error, and nothing is known of either. -/
def GateCode.compare (code : GateCode) (half : Nat)
    (original rebuilt : Object) : Outcome :=
  if half = 0 then .originalFailed
  else code.loop half original rebuilt (original.size + 1) code.start

section Proof

variable {code : GateCode} {a b : List UInt8}

/-- What holds between two turns: the invariant, for every position. -/
private structure Between (a b : List UInt8) (gate : GateState) : Prop where
  left : gate.compared ≤ a.length
  right : gate.compared ≤ b.length
  holds : ∀ k, k < limit → GateInvariant gate
    { k := k, original := a.getD k 0, rebuilt := b.getD k 0,
      allEqual := a.take gate.compared == b.take gate.compared }

private theorem start_compared (facts : code.Facts) :
    code.start.compared = 0 := by
  have h := facts.base ⟨0, 0, 1, true⟩ (by decide) rfl
  obtain ⟨h1, h2⟩ := h
  simp at h1 h2
  rcases h1 with h1 | h1
  · simp [h1] at h2
  · exact h1

private theorem between_start (facts : code.Facts) :
    Between a b code.start := by
  have zero := start_compared facts
  refine ⟨by omega, by omega, fun k hk => ?_⟩
  exact facts.base _ hk (by simp [zero])

private theorem take_succ_beq (n : Nat) (ha : n < a.length)
    (hb : n < b.length) :
    (a.take (n + 1) == b.take (n + 1)) =
      ((a.take n == b.take n) && a.getD n 0 == b.getD n 0) := by
  rw [Bool.eq_iff_iff]
  simp only [beq_iff_eq, Bool.and_eq_true]
  rw [List.take_succ_eq_append_getElem ha, List.take_succ_eq_append_getElem hb]
  simp only [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem ha,
    List.getElem?_eq_getElem hb, Option.getD_some]
  constructor
  · intro h
    have := List.append_inj h (by simp; omega)
    simpa using this
  · rintro ⟨h1, h2⟩
    rw [h1, h2]

private theorem between_step (facts : code.Facts) (fits : a.length < limit)
    {gate : GateState} (h : Between a b gate) (ha : gate.compared < a.length)
    (hb : gate.compared < b.length) :
    Between a b
      (code.step gate (a.getD gate.compared 0) (b.getD gate.compared 0)) ∧
    (code.step gate (a.getD gate.compared 0)
      (b.getD gate.compared 0)).compared = gate.compared + 1 := by
  have count := facts.count gate (a.getD gate.compared 0)
    (b.getD gate.compared 0) (by omega)
  refine ⟨⟨by omega, by omega, fun k hk => ?_⟩, count⟩
  rw [count, take_succ_beq _ ha hb]
  exact facts.step gate _ _ _ (by omega) hk (h.holds k hk)
    (fun e => by subst e; exact ⟨rfl, rfl⟩)

private theorem slice_succ (l : List UInt8) (c n : Nat) (h : c < l.length) :
    (l.drop c).take (n + 1) = l.getD c 0 :: (l.drop (c + 1)).take n := by
  rw [List.drop_eq_getElem_cons h, List.take_succ_cons]
  simp [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem h]

private theorem between_feed (facts : code.Facts) (fits : a.length < limit)
    (n : Nat) : ∀ {gate : GateState}, Between a b gate →
    gate.compared + n ≤ a.length → gate.compared + n ≤ b.length →
    Between a b (code.feed gate (((a.drop gate.compared).take n).zip
      ((b.drop gate.compared).take n))) ∧
    (code.feed gate (((a.drop gate.compared).take n).zip
      ((b.drop gate.compared).take n))).compared = gate.compared + n := by
  induction n with
  | zero => intro gate h _ _; simpa [GateCode.feed] using h
  | succ n ih =>
    intro gate h ha hb
    obtain ⟨next, count⟩ :=
      between_step facts fits h (by omega) (by omega)
    have rest := ih next (by omega) (by omega)
    rw [slice_succ a _ _ (by omega), slice_succ b _ _ (by omega)]
    rw [count] at rest
    simp only [List.zip_cons_cons, GateCode.feed, List.foldl_cons] at rest ⊢
    exact ⟨rest.1, by omega⟩

private theorem finish_same (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has b) {gate : GateState}
    (h : Between a b gate) (e : code.finish original rebuilt gate = .same) :
    a = b := by
  have e : code.same gate original.size rebuilt.size = true := by
    unfold GateCode.finish at e
    split at e <;> simp_all
  rw [ha.size, hb.size] at e
  have sizes := facts.sizes gate _ _ _ ha.fits hb.fits
    (by decide : 0 < limit) h.left (h.holds 0 (by decide)) e
  apply List.ext_getElem sizes
  intro k h1 h2
  have := facts.bytes gate _ _ _ ha.fits hb.fits
    (Nat.lt_trans h1 ha.fits) h.left (h.holds k (Nat.lt_trans h1 ha.fits)) e h1
  simpa [List.getD_eq_getElem?_getD, h1, h2] using this

private theorem loop_same (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has b) (half turns : Nat) :
    ∀ gate, Between a b gate →
      code.loop half original rebuilt turns gate = .same → a = b := by
  induction turns with
  | zero => intro gate _ e; simp [GateCode.loop] at e
  | succ turns ih =>
    intro gate h e
    unfold GateCode.loop at e
    split at e
    · rename_i more
      have sa := ha.size
      have sb := hb.size
      simp only at e
      split at e
      · simp at e
      · rename_i expected he
        split at e
        · simp at e
        · rename_i found hf
          have he := ha.read _ _ _ (by omega) he
          have hf := hb.read _ _ _ (by omega) hf
          subst he hf
          exact ih _ (between_feed facts ha.fits _ h (by omega) (by omega)).1 e
    · exact finish_same facts ha hb h e

/-- **Nothing passes the gate but the same bytes.** -/
theorem compare_same (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has b) (half : Nat)
    (e : code.compare half original rebuilt = .same) : a = b := by
  unfold GateCode.compare at e
  split at e
  · simp at e
  · exact loop_same facts ha hb half _ _ (between_start facts) e

private theorem loop_ends (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has b) {half : Nat} (room : 0 < half)
    (turns : Nat) : ∀ gate, Between a b gate →
      original.size < turns + gate.compared →
      code.loop half original rebuilt turns gate ≠ .outOfTurns := by
  induction turns with
  | zero => intro gate h l; have := h.left; have := ha.size; omega
  | succ turns ih =>
    intro gate h l
    unfold GateCode.loop
    split
    · rename_i more
      have sa := ha.size
      have sb := hb.size
      simp only
      split
      · simp
      · rename_i expected he
        split
        · simp
        · rename_i found hf
          have he := ha.read _ _ _ (by omega) he
          have hf := hb.read _ _ _ (by omega) hf
          subst he hf
          have next := between_feed facts ha.fits
            (min half (min original.size rebuilt.size - gate.compared)) h
            (by omega) (by omega)
          exact ih _ next.1 (by omega)
    · unfold GateCode.finish
      split <;> simp

/-- The loop ends, whatever the objects are. -/
theorem compare_ends (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has b) (half : Nat) :
    code.compare half original rebuilt ≠ .outOfTurns := by
  unfold GateCode.compare
  split
  · simp
  · exact loop_ends facts ha hb (by omega) _ _ (between_start facts) (by omega)

private theorem loop_passes (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has a) (oka : original.Sound)
    (okb : rebuilt.Sound) (half turns : Nat) :
    ∀ gate, Between a a gate →
      code.loop half original rebuilt turns gate = .same ∨
      code.loop half original rebuilt turns gate = .outOfTurns := by
  have sa := ha.size
  have sb := hb.size
  induction turns with
  | zero => intro gate _; right; rfl
  | succ turns ih =>
    intro gate h
    have flag : gate.same = true := by
      simpa using (h.holds 0 (by decide)).2
    unfold GateCode.loop
    split
    · rename_i more
      simp only
      split
      · rename_i none
        have := oka gate.compared
          (min half (min original.size rebuilt.size - gate.compared)) (by omega)
        simp [none] at this
      · rename_i expected he
        split
        · rename_i none
          have := okb gate.compared
            (min half (min original.size rebuilt.size - gate.compared))
            (by omega)
          simp [none] at this
        · rename_i found hf
          have he := ha.read _ _ _ (by omega) he
          have hf := hb.read _ _ _ (by omega) hf
          subst he hf
          exact ih _ (between_feed facts ha.fits _ h (by omega) (by omega)).1
    · rename_i done
      left
      have all : gate.compared = a.length := by
        have := h.left
        simp only [flag, true_and] at done
        omega
      unfold GateCode.finish
      cases e : code.same gate original.size rebuilt.size with
      | true => simp
      | false =>
        rw [sa, sb] at e
        have := facts.soundDataRefused gate _ _ _ ha.fits ha.fits
          (by decide : 0 < limit) h.left (h.holds 0 (by decide)) e
        simp [all] at this

/-- Sound data passes the gate. -/
theorem compare_passes (facts : code.Facts) {original rebuilt : Object}
    (ha : original.Has a) (hb : rebuilt.Has a) (oka : original.Sound)
    (okb : rebuilt.Sound) {half : Nat} (room : 0 < half) :
    code.compare half original rebuilt = .same := by
  have ends := compare_ends facts ha hb half
  unfold GateCode.compare at ends ⊢
  split
  · omega
  · rename_i some_
    simp only [some_, ite_false] at ends
    rcases loop_passes facts ha hb oka okb half (original.size + 1) _
      (between_start facts) with h | h
    · exact h
    · exact absurd h ends

end Proof

/-- GateState of gate.cc. -/
def gateCode : GateCode where
  start := { compared := 0, same := true }
  step gate original rebuilt :=
    { compared := gate.compared + 1,
      same := gate.same && original == rebuilt }
  same gate originalSize rebuiltSize :=
    gate.same && originalSize == rebuiltSize && gate.compared == originalSize

/-- The facts do not contradict each other: the code as it is written has them.
Were they contradictory, everything would follow from them. -/
theorem gateCode_facts : gateCode.Facts where
  base := by intro ghost _ h; simp [GateInvariant, gateCode, h]
  sizes := by intro gate ghost _ _ _ _ _ _ _ h; simp [gateCode] at h; omega
  bytes := by
    intro gate ghost _ _ _ _ _ _ inv h k
    simp [gateCode] at h
    obtain ⟨⟨h1, _⟩, h3⟩ := h
    rcases inv.1 with i | i | i
    · simp [h1] at i
    · omega
    · exact i
  soundDataRefused := by
    intro gate ghost _ _ _ _ _ _ inv h
    have := inv.2
    simp [gateCode] at h
    cases same : gate.same <;> simp_all
    omega
  count := by intros; rfl
  step := by
    intro gate ghost original rebuilt _ _ inv at_k
    obtain ⟨sound, all⟩ := inv
    refine ⟨?_, by simp [gateCode, all]⟩
    simp only [gateCode]
    by_cases e : original = rebuilt
    · rcases sound with s | s | s
      · simp [s]
      · by_cases k : gate.compared = ghost.k
        · obtain ⟨h1, h2⟩ := at_k k
          right; right; rw [← h1, ← h2, e]
        · right; left; omega
      · exact .inr (.inr s)
    · left; simp [e]

end Refold
