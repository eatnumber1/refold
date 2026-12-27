-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Store
/-!
What Store::Free removes, and why no object that is needed notices
(DESIGN.md, "Better compression in later versions").

It does two things. The bytes of a needed object that a recipe took the place of
go by the step `removeStored` of Store.lean, once the recipe was proved again.
Those of one that failed stay.
Then all that is not needed goes at once, which is `Sweep` here.

Here the files of a manifest that was asked for are roots too, as AskedFor has
them.

Proved: with a set that has the roots and, with each object, the inputs of its
recipe, both leave every root with its bytes, whatever steps came before or come
after. Store::CheckClosed looks that the set is one, right before anything is
removed.

By hand: that `Sweep` is what the loop at the end of Free does. It says nothing
of what is not needed, so a crash within the loop leaves one too.
-/
namespace Refold

/-- What CheckClosed looks for. -/
structure Closed (store : Store) (roots needed : Id → Prop) : Prop where
  roots : ∀ id, roots id → needed id
  inputs : ∀ id, needed id → ∀ input ∈ store.inputsOf id, needed input

/-- Nothing is said of what is not needed: it may be gone, wholly or in part. -/
structure Sweep (needed : Id → Prop) (before after : Store) : Prop where
  bytes : ∀ id, needed id → after.bytes id = before.bytes id
  recipe : ∀ id, needed id → after.recipe id = before.recipe id

/-- **A sweep changes no needed object.** -/
theorem sweep_keeps {roots needed : Id → Prop} {before after : Store}
    (closed : Closed before roots needed) (sweep : Sweep needed before after)
    {id : Id} {content : Content} (h : Gets before id content)
    (need : needed id) : Gets after id content := by
  refine Gets.rec
    (motive_1 := fun id content _ => needed id → Gets after id content)
    (motive_2 := fun ids contents _ => (∀ id ∈ ids, needed id) →
      GetsAll after ids contents)
    ?_ ?_ ?_ ?_ h need
  · intro id content e need
    exact .stored ((sweep.bytes _ need).trans e)
  · intro id recipe contents content none e _ result ih need
    refine .derived ((sweep.bytes _ need).trans none)
      ((sweep.recipe _ need).trans e) (ih ?_) result
    intro input there
    exact closed.inputs id need input (by simpa [Store.inputsOf, e] using there)
  · intro _; exact .nil
  · intro _ _ _ _ _ _ one all need
    exact .cons (one (need _ (by simp)))
      (all fun other there => need other (by simp [there]))

/-- What may happen to a store in its life: the steps, and sweeps with whatever
set was needed then. -/
inductive Life (gate : GateCode) (search : ComeUponCode) (roots : Id → Prop) :
    Store → Store → Prop where
  | none {store} : Life gate search roots store store
  | step {first second third} : Life gate search roots first second →
    Step gate search second third → Life gate search roots first third
  | sweep {first second third needed} : Life gate search roots first second →
    Closed second roots needed → Sweep needed second third →
    Life gate search roots first third

/-- **No root is lost:** through any number of steps and sweeps, the store
answers each object that it was asked to keep with the bytes that it had. -/
theorem no_root_is_lost {gate : GateCode} {search : ComeUponCode}
    (gateFacts : gate.Facts) (searchFacts : search.Facts) {roots : Id → Prop}
    {before after : Store} (life : Life gate search roots before after)
    {id : Id} (root : roots id) {content : Content}
    (h : Gets before id content) : Gets after id content := by
  induction life with
  | none => exact h
  | step _ last ih => exact step_keeps gateFacts searchFacts last ih
  | sweep _ closed last ih =>
    exact sweep_keeps closed last ih (closed.roots id root)

end Refold
