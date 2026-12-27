-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Gate
/-!
A container of any size as a list of any number of pieces (CheckPieces,
refold/core/pieces.h and pieces.cc).

`CoverageCode.Facts` says what crux-llvm proves of `Coverage::Step`
(refold/core/proof/coverage_proof.cc), and `GateCode.Facts` what it proves of
the gate. Proved: whatever a Splitter proposes, putting the pieces together
that `checkPieces` answers gives back the container.

By hand: that the facts say what the proofs check, and that `checkPieces` is
what CheckPieces does.
-/
namespace Refold

structure Coverage where
  size : Nat
  covered : Nat

/-- `Invariant` of coverage_proof.cc: of the pieces so far, `holders` have the
byte at `k`. -/
def CoverageInvariant (coverage : Coverage) (k holders : Nat) : Prop :=
  coverage.covered ≤ coverage.size ∧
  holders = if k < coverage.covered then 1 else 0

/-- `Coverage::Step`: whether the piece is taken, and the state after it. -/
abbrev CoverageCode := Coverage → (piece : Nat) → Bool × Coverage

/-- What crux-llvm shows of it; each field has the name of its check. -/
structure CoverageCode.Facts (code : CoverageCode) : Prop where
  empty : ∀ coverage piece, coverage.size < limit → piece < limit →
    coverage.covered ≤ coverage.size → (code coverage piece).1 = true →
    piece ≠ 0
  refused : ∀ coverage piece, coverage.size < limit → piece < limit →
    coverage.covered ≤ coverage.size → (code coverage piece).1 = false →
    (code coverage piece).2.covered = coverage.covered
  fits : ∀ coverage piece, coverage.size < limit → piece < limit →
    coverage.covered ≤ coverage.size → (code coverage piece).1 = false →
    piece = 0 ∨ coverage.size - coverage.covered < piece
  size : ∀ coverage piece, coverage.size < limit → piece < limit →
    coverage.covered ≤ coverage.size →
    (code coverage piece).2.size = coverage.size
  step : ∀ coverage piece k holders, coverage.size < limit → piece < limit →
    k < limit → CoverageInvariant coverage k holders →
    CoverageInvariant (code coverage piece).2 k
      (if (code coverage piece).1 = true ∧ coverage.covered ≤ k ∧
        k - coverage.covered < piece then holders + 1 else holders)

/-- What a Splitter proposes: raw, or an object that is said to be the piece.
`none` is a derivation that could not be opened. -/
structure Proposed (Reason : Type) where
  size : Nat
  derivation : Option (Option Object)
  reason : Reason

/-- What is kept: raw pieces, whose bytes are the container's own and are
stored, and derived ones. -/
inductive Piece (Reason : Type) where
  | raw (size : Nat) (reason : Reason)
  | derived (size : Nat) (object : Object)

/-- The bytes that each object has. -/
abbrev Contents := Object → List UInt8

variable {Reason : Type}

/-- The bytes of the pieces, one after another, from `offset` on: of a raw one
those stored from the container, of a derived one those of its object. -/
def together (contents : Contents) (container : List UInt8) :
    (offset : Nat) → List (Piece Reason) → List UInt8
  | _, [] => []
  | offset, .raw size _ :: rest =>
    (container.drop offset).take size ++
      together contents container (offset + size) rest
  | offset, .derived size object :: rest =>
    contents object ++ together contents container (offset + size) rest

/-- AppendRaw, on the pieces in reverse. -/
def appendRaw [DecidableEq Reason] (reversed : List (Piece Reason))
    (size : Nat) (reason : Reason) : List (Piece Reason) :=
  match reversed with
  | .raw before same :: rest =>
    if same = reason then .raw (before + size) same :: rest
    else .raw size reason :: reversed
  | _ => .raw size reason :: reversed

/-- Reading the piece at `offset` of the container. -/
def slice (container : Object) (offset size : Nat) : Object where
  size := size
  read at_ count := container.read (offset + at_) count

/-- Whether a derivation is kept. `none`: the container could not be read. -/
def keeps (gate : GateCode) (half : Nat) (expected : Object) :
    Option Object → Option Bool
  | none => some false
  | some rebuilt =>
    match gate.compare half expected rebuilt with
    | .same => some true
    | .originalFailed | .outOfTurns => none
    | .differs | .rebuiltFailed => some false

/-- The loop of CheckPieces. `none` is an error. `failed` is why the piece at an
offset is not what was proposed, which may be another reason for each. -/
def checkLoop [DecidableEq Reason] (gate : GateCode) (step : CoverageCode)
    (half : Nat) (failed : Nat → Reason) (container : Object) :
    List (Proposed Reason) → Coverage → List (Piece Reason) →
      Option (Coverage × List (Piece Reason))
  | [], coverage, reversed => some (coverage, reversed)
  | piece :: rest, coverage, reversed =>
    match step coverage piece.size with
    | (false, _) => none
    | (true, next) =>
      match piece.derivation with
      | none =>
        checkLoop gate step half failed container rest next
          (appendRaw reversed piece.size piece.reason)
      | some derivation =>
        match keeps gate half (slice container coverage.covered piece.size)
            derivation, derivation with
        | none, _ => none
        | some true, some object =>
          checkLoop gate step half failed container rest next
            (.derived piece.size object :: reversed)
        | some _, _ =>
          checkLoop gate step half failed container rest next
            (appendRaw reversed piece.size (failed coverage.covered))

/-- CheckPieces. `missing` is the reason of the rest that no piece has. -/
def checkPieces [DecidableEq Reason] (gate : GateCode) (step : CoverageCode)
    (half : Nat)
    (failed : Nat → Reason) (missing : Reason) (container : Object)
    (proposed : List (Proposed Reason)) : Option (List (Piece Reason)) :=
  match checkLoop gate step half failed container proposed
      { size := container.size, covered := 0 } [] with
  | none => none
  | some (coverage, reversed) =>
    let left := coverage.size - coverage.covered
    if (step coverage left).1 = true then
      some (appendRaw reversed left missing).reverse
    else some reversed.reverse

section Proof

variable {gate : GateCode} {step : CoverageCode} {contents : Contents}
  {bytes : List UInt8}

/-- A taken piece covers its bytes and no others. -/
private theorem taken (facts : step.Facts) (coverage : Coverage) (piece : Nat)
    (fits : coverage.size < limit) (small : piece < limit)
    (inside : coverage.covered ≤ coverage.size)
    (h : (step coverage piece).1 = true) :
    (step coverage piece).2.covered = coverage.covered + piece ∧
    (step coverage piece).2.size = coverage.size ∧
    coverage.covered + piece ≤ coverage.size := by
  have size := facts.size coverage piece fits small inside
  have at_ := fun k hk => facts.step coverage piece k _ fits small hk
    ⟨inside, rfl⟩
  have bound := (at_ 0 (by decide)).1
  have covered :
      (step coverage piece).2.covered = coverage.covered + piece := by
    rcases Nat.lt_trichotomy (step coverage piece).2.covered
      (coverage.covered + piece) with less | same | more
    · have := (at_ (step coverage piece).2.covered (by omega)).2
      simp only [h, true_and, Nat.lt_irrefl, ite_false] at this
      split at this <;> (try split at this) <;> omega
    · exact same
    · have := (at_ (coverage.covered + piece) (by omega)).2
      simp only [h, true_and] at this
      split at this <;> (try split at this) <;> (try split at this) <;> omega
  exact ⟨covered, size, by omega⟩

/-- The pieces so far, in reverse, are the first `covered` bytes. -/
private inductive Covers (contents : Contents) (container : List UInt8) :
    List (Piece Reason) → Nat → Prop where
  | none : Covers contents container [] 0
  | raw {reversed covered size reason} :
    Covers contents container reversed covered →
    Covers contents container (.raw size reason :: reversed) (covered + size)
  | derived {reversed covered size object} :
    Covers contents container reversed covered →
    contents object = (container.drop covered).take size →
    Covers contents container (.derived size object :: reversed)
      (covered + size)

private theorem covers_append [DecidableEq Reason]
    {reversed : List (Piece Reason)} {covered : Nat}
    (h : Covers contents bytes reversed covered) (size : Nat)
    (reason : Reason) :
    Covers contents bytes (appendRaw reversed size reason)
      (covered + size) := by
  unfold appendRaw
  split
  · split
    · cases h with
      | raw before =>
        rw [Nat.add_assoc]
        exact .raw before
    · exact .raw h
  · exact .raw h

private def total : List (Piece Reason) → Nat
  | [] => 0
  | .raw size _ :: rest => size + total rest
  | .derived size _ :: rest => size + total rest

private theorem together_concat (container : List UInt8)
    (first : List (Piece Reason)) (last : Piece Reason) : ∀ offset,
    together contents container offset (first ++ [last]) =
      together contents container offset first ++
        together contents container (offset + total first) [last] := by
  induction first with
  | nil => intro offset; simp [together, total]
  | cons piece rest ih =>
    intro offset
    cases piece <;> simp [together, total, ih, Nat.add_assoc]

private theorem total_concat (first : List (Piece Reason))
    (last : Piece Reason) :
    total (first ++ [last]) = total first + total [last] := by
  induction first with
  | nil => simp [total]
  | cons piece rest ih => cases piece <;> simp [total, ih] <;> omega

private theorem covers_together {reversed : List (Piece Reason)} {covered : Nat}
    (h : Covers contents bytes reversed covered) :
    total reversed.reverse = covered ∧
    together contents bytes 0 reversed.reverse = bytes.take covered := by
  induction h with
  | none => simp [together, total]
  | raw _ ih =>
    rw [List.reverse_cons]
    refine ⟨by rw [total_concat, ih.1]; simp [total], ?_⟩
    rw [together_concat, ih.1, ih.2, List.take_add]
    simp [together]
  | derived _ e ih =>
    rw [List.reverse_cons]
    refine ⟨by rw [total_concat, ih.1]; simp [total], ?_⟩
    rw [together_concat, ih.1, ih.2, List.take_add]
    simp [together, e]

private theorem slice_has {container : Object} (h : container.Has bytes)
    (offset size : Nat) (inside : offset + size ≤ bytes.length) :
    (slice container offset size).Has ((bytes.drop offset).take size) where
  size := by simp [slice]; omega
  fits := by have := h.fits; simp; omega
  read := by
    intro at_ count read fits e
    simp at fits
    have := h.read _ _ _ (by omega) e
    rw [this, List.drop_take, List.take_take, List.drop_drop]
    congr 1; omega

private theorem check_covers [DecidableEq Reason]
    (gateFacts : gate.Facts) (facts : step.Facts)
    {container : Object} (has : container.Has bytes) (half : Nat)
    (failed : Nat → Reason) (proposed : List (Proposed Reason))
    (small : ∀ piece ∈ proposed, piece.size < limit)
    (objects : ∀ piece ∈ proposed, ∀ object,
      piece.derivation = some (some object) → object.Has (contents object)) :
    ∀ coverage reversed, coverage.size = bytes.length →
      coverage.covered ≤ coverage.size →
      Covers contents bytes reversed coverage.covered →
      ∀ last pieces, checkLoop gate step half failed container proposed
        coverage reversed = some (last, pieces) →
        last.size = bytes.length ∧ last.covered ≤ last.size ∧
          Covers contents bytes pieces last.covered := by
  induction proposed with
  | nil =>
    intro coverage reversed size inside covers last pieces e
    simp only [checkLoop, Option.some.injEq, Prod.mk.injEq] at e
    obtain ⟨rfl, rfl⟩ := e
    exact ⟨size, inside, covers⟩
  | cons piece rest ih =>
    intro coverage reversed size inside covers last pieces e
    have fits := has.fits
    have next := taken facts coverage piece.size (by omega)
      (small piece (by simp)) inside
    have ih := ih (fun p h => small p (by simp [h]))
      (fun p h => objects p (by simp [h]))
    unfold checkLoop at e
    split at e
    · simp at e
    · rename_i after stepped
      simp only [stepped, forall_const] at next
      obtain ⟨covered, same, within⟩ := next
      split at e
      · refine ih _ _ (by omega) (by omega) ?_ _ _ e
        rw [covered]
        exact covers_append covers _ _
      · rename_i derivation given
        split at e
        · simp at e
        · rename_i object kept
          refine ih _ _ (by omega) (by omega) ?_ _ _ e
          rw [covered]
          refine .derived covers ?_
          have object_has := objects piece (by simp) object given
          have passed : gate.compare half
              (slice container coverage.covered piece.size) object = .same := by
            unfold keeps at kept
            split at kept
            · simp at kept
            · split at kept <;> simp_all
          exact (compare_same gateFacts
            (slice_has has _ _ (by omega)) object_has half passed).symm
        · refine ih _ _ (by omega) (by omega) ?_ _ _ e
          rw [covered]
          exact covers_append covers _ _

/-- **The pieces that CheckPieces answers are the container,** whatever was
proposed. -/
theorem checkPieces_together [DecidableEq Reason]
    (gateFacts : gate.Facts) (facts : step.Facts)
    {container : Object} (has : container.Has bytes) (half : Nat)
    (failed : Nat → Reason) (missing : Reason) (proposed : List (Proposed Reason))
    (small : ∀ piece ∈ proposed, piece.size < limit)
    (objects : ∀ piece ∈ proposed, ∀ object,
      piece.derivation = some (some object) → object.Has (contents object))
    {pieces : List (Piece Reason)}
    (e : checkPieces gate step half failed missing container proposed =
      some pieces) :
    together contents bytes 0 pieces = bytes := by
  have fits := has.fits
  unfold checkPieces at e
  split at e
  · simp at e
  · rename_i coverage reversed looped
    obtain ⟨size, inside, covers⟩ := check_covers gateFacts facts has half
      failed proposed small objects _ _ has.size (Nat.zero_le _) .none _ _
      looped
    simp only at e
    split at e
    · simp only [Option.some.injEq] at e
      subst e
      have := (covers_together (covers_append covers
        (coverage.size - coverage.covered) missing)).2
      rw [this]
      apply List.take_of_length_le
      omega
    · rename_i refused
      simp only [Option.some.injEq] at e
      subst e
      have := facts.fits coverage (coverage.size - coverage.covered)
        (by omega) (by omega) inside (by simpa using refused)
      rw [(covers_together covers).2]
      apply List.take_of_length_le
      omega

end Proof

/-- Coverage::Step of pieces.cc. -/
def coverageStep : CoverageCode := fun coverage piece =>
  if piece = 0 ∨ coverage.size - coverage.covered < piece then (false, coverage)
  else (true, { coverage with covered := coverage.covered + piece })

/-- The facts do not contradict each other: the code as written has them. -/
theorem coverageStep_facts : coverageStep.Facts := by
  constructor <;> intro coverage piece <;> unfold coverageStep <;> split <;>
    simp_all [CoverageInvariant] <;> intros <;> (try split) <;> (try split) <;>
    (try split) <;> omega

end Refold
