-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/-!
The check of one part of an object against the object's id, for objects of any
size (refold/core/hash_tree.h and hash_tree.cc).

Proved: whatever the kept hashes say, a part that passes is the part of the
object that has the id. And with the hashes that TreeHasher keeps, each part of
the object does pass.

Taken for granted: that two inputs of BLAKE3 never have one hash (`Hashes`), and
that the turns lead to a part of the object's own tree (`there`). PartChecker
takes the turns from the number of the part and from the size, which is what the
file or the recipe says and is not proven. The number is in the hash of a part,
so another size gives no wrong part, but that is an argument and not a theorem.

By hand: that `check` is what PartChecker::Check does (HashOf is the way down).
That the turns lead to the part of that number is tested (hash_tree_test.cc).
-/
namespace Refold

/-- The hash of a part, which has its number in it, and that of two hashes, the
two under the id or others. -/
structure Hashes (H : Type) where
  part : Nat → List UInt8 → H
  node : Bool → H → H → H
  part_injective : ∀ {i j a b}, part i a = part j b → i = j ∧ a = b
  node_injective : ∀ {r s a b c d}, node r a b = node s c d → a = c ∧ b = d

/-- The parts of an object under one node. A node that is left over in a level
has the hash of the one above it, so it is no node here. -/
inductive PartTree where
  | part (number : Nat) (bytes : List UInt8)
  | node (left right : PartTree)

/-- `top`: whether it is the tree of the whole object. -/
def PartTree.hash {H : Type} (hashes : Hashes H) (top : Bool) : PartTree → H
  | .part number bytes => hashes.part number bytes
  | .node left right =>
    hashes.node top (left.hash hashes false) (right.hash hashes false)

/-- A turn to the right is `true`. -/
def PartTree.at : PartTree → List Bool → Option PartTree
  | tree, [] => some tree
  | .part _ _, _ :: _ => none
  | .node left right, turn :: turns =>
    if turn then right.at turns else left.at turns

/-- The way down from a hash that is proven. `kept` gives for each node on the way
the two hashes that are read for it, which may be anything. -/
def descend {H : Type} [DecidableEq H] (hashes : Hashes H) :
    Bool → H → List (Bool × H × H) → Option H
  | _, proven, [] => some proven
  | top, proven, (turn, left, right) :: kept =>
    if hashes.node top left right = proven then
      descend hashes false (if turn then right else left) kept
    else none

/-- Whether the part `number` with these `bytes` passes. -/
def check {H : Type} [DecidableEq H] (hashes : Hashes H) (id : H)
    (kept : List (Bool × H × H)) (number : Nat) (bytes : List UInt8) : Bool :=
  descend hashes true id kept = some (hashes.part number bytes)

/-- What is proven on the way is the hash of what is there. -/
theorem descend_proves {H : Type} [DecidableEq H] (hashes : Hashes H)
    (tree : PartTree) (top : Bool) (kept : List (Bool × H × H)) (found : H)
    (below : PartTree) (there : tree.at (kept.map (·.1)) = some below)
    (passes : descend hashes top (tree.hash hashes top) kept = some found) :
    ∃ still, found = below.hash hashes still := by
  induction kept generalizing tree top with
  | nil =>
    simp only [List.map_nil, PartTree.at, Option.some.injEq] at there
    simp only [descend, Option.some.injEq] at passes
    exact ⟨top, by rw [← passes, there]⟩
  | cons one kept ih =>
    obtain ⟨turn, left, right⟩ := one
    cases tree with
    | part _ _ => simp [PartTree.at] at there
    | node first second =>
      simp only [descend] at passes
      split at passes
      · rename_i same
        obtain ⟨rfl, rfl⟩ := hashes.node_injective same
        simp only [List.map_cons, PartTree.at] at there
        cases turn
        · exact ih first false there passes
        · exact ih second false there passes
      · contradiction

/-- A part that passes is that of the object, whatever is kept. -/
theorem check_proves {H : Type} [DecidableEq H] (hashes : Hashes H)
    (tree : PartTree) (kept : List (Bool × H × H)) (number original : Nat)
    (bytes content : List UInt8)
    (there : tree.at (kept.map (·.1)) = some (.part original content))
    (passes : check hashes (tree.hash hashes true) kept number bytes = true) :
    number = original ∧ bytes = content := by
  simp only [check, decide_eq_true_eq] at passes
  obtain ⟨_, same⟩ := descend_proves hashes tree true kept _ _ there passes
  exact hashes.part_injective same

/-- The hashes that are kept for the way of these turns. -/
def PartTree.kept {H : Type} (hashes : Hashes H) :
    PartTree → List Bool → List (Bool × H × H)
  | .node left right, turn :: turns =>
    (turn, left.hash hashes false, right.hash hashes false) ::
      (if turn then right else left).kept hashes turns
  | _, _ => []

/-- Each part of the object passes with the hashes that were kept of it. -/
theorem check_passes {H : Type} [DecidableEq H] (hashes : Hashes H)
    (tree : PartTree) (turns : List Bool) (number : Nat) (content : List UInt8)
    (there : tree.at turns = some (.part number content)) :
    check hashes (tree.hash hashes true) (tree.kept hashes turns) number
      content = true := by
  simp only [check, decide_eq_true_eq]
  suffices ∀ top, descend hashes top (tree.hash hashes top)
      (tree.kept hashes turns) = some (hashes.part number content) from this true
  intro top
  induction turns generalizing tree top with
  | nil =>
    simp only [PartTree.at, Option.some.injEq] at there
    subst there
    simp [PartTree.kept, descend, PartTree.hash]
  | cons turn turns ih =>
    cases tree with
    | part _ _ => simp [PartTree.at] at there
    | node left right =>
      simp only [PartTree.at] at there
      simp only [PartTree.kept, descend, PartTree.hash, ite_true]
      cases turn
      · exact ih left there false
      · exact ih right there false

end Refold
