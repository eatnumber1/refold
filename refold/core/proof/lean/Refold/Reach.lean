-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/-!
The search for a circle, in a graph of any size (Reaches, refold/core/reach.h
and reach.cc).

`ComeUponCode.Facts` says what crux-llvm proves of its step
(refold/core/proof/reach_proof.cc). Proved: if the search answers that the
target is not there, no chain of inputs leads to it.

By hand: that the facts say what the proof checks, that `reaches` is the loop of
Reaches, and that it ends: it looks at an object once, and there are finitely
many.
-/
namespace Refold

abbrev Id := Nat

/-- `SeenObjects`. -/
structure Seen where
  seen : Id → Prop
  later : List Id

/-- `ComeUpon`: whether `id` is the target, and what is seen after it. -/
abbrev ComeUponCode := Seen → (id target : Id) → Bool × Seen

/-- What crux-llvm shows of it, for any one object `a`. -/
structure ComeUponCode.Facts (code : ComeUponCode) : Prop where
  target : ∀ objects id target,
    (code objects id target).1 = true ↔ id = target
  seen : ∀ objects id target, (code objects id target).1 = false →
    (code objects id target).2.seen id
  others : ∀ objects id target a, (code objects id target).1 = false →
    a ≠ id → ((code objects id target).2.seen a ↔ objects.seen a)
  /-- A new object is put off, and one that was seen is not put off again. The
  harness does not count how often. -/
  once : ∀ objects id target a, (code objects id target).1 = false →
    (a ∈ (code objects id target).2.later ↔
      a ∈ objects.later ∨ (a = id ∧ ¬objects.seen id))

/-- One of the two loops over ids. `none`: the target was found. -/
def ComeUponCode.comeUponAll (code : ComeUponCode) (target : Id) :
    List Id → Seen → Option Seen
  | [], objects => some objects
  | id :: rest, objects =>
    match code objects id target with
    | (true, _) => none
    | (false, next) => code.comeUponAll target rest next

/-- The loop over what is still to be looked at, `turns` at most. `none` is no
answer: a turn too many. -/
def ComeUponCode.search (code : ComeUponCode) (inputsOf : Id → List Id)
    (target : Id) : (turns : Nat) → Seen → Option Bool
  | 0, _ => none
  | turns + 1, objects =>
    match objects.later with
    | [] => some false
    | next :: later =>
      match code.comeUponAll target (inputsOf next)
          { objects with later := later } with
      | none => some true
      | some after => code.search inputsOf target turns after

def ComeUponCode.reaches (code : ComeUponCode) (inputsOf : Id → List Id)
    (turns : Nat) (from_ : List Id) (target : Id) : Option Bool :=
  match code.comeUponAll target from_ { seen := fun _ => False, later := [] } with
  | none => some true
  | some objects => code.search inputsOf target turns objects

/-- `Leads inputsOf a b`: `b` is `a`, or an input of it, or of one of its
inputs, and so on. -/
inductive Leads (inputsOf : Id → List Id) : Id → Id → Prop where
  | here {a} : Leads inputsOf a a
  | input {a b c} : b ∈ inputsOf a → Leads inputsOf b c → Leads inputsOf a c

section Proof

variable {code : ComeUponCode} {inputsOf : Id → List Id} {target : Id}

/-- What holds between two turns. The inputs of `open_` are being come upon. -/
private structure Closed (inputsOf : Id → List Id) (target : Id)
    (open_ : Id → Prop) (objects : Seen) : Prop where
  missed : ¬objects.seen target
  inputs : ∀ a, objects.seen a → a ∈ objects.later ∨ open_ a ∨
    ∀ b ∈ inputsOf a, objects.seen b

private theorem all_closed (facts : code.Facts) (open_ : Id → Prop)
    (ids : List Id) : ∀ objects after,
    code.comeUponAll target ids objects = some after →
    Closed inputsOf target open_ objects →
    Closed inputsOf target open_ after ∧ (∀ a, objects.seen a → after.seen a) ∧
      ∀ id ∈ ids, after.seen id := by
  induction ids with
  | nil =>
    intro objects after e closed
    simp only [ComeUponCode.comeUponAll, Option.some.injEq] at e
    subst e
    exact ⟨closed, fun _ h => h, by simp⟩
  | cons id rest ih =>
    intro objects after e closed
    unfold ComeUponCode.comeUponAll at e
    split at e
    · simp at e
    · rename_i next stepped
      have missed : (code objects id target).1 = false := by rw [stepped]
      have seen := facts.seen _ _ _ missed
      have others := fun a => facts.others _ _ _ a missed
      have once := fun a => facts.once _ _ _ a missed
      have not_target : id ≠ target := by
        intro same
        have := (facts.target objects id target).mpr same
        simp [missed] at this
      rw [stepped] at seen others once
      simp only at seen others once
      have grows : ∀ a, objects.seen a → next.seen a := by
        intro a h
        by_cases same : a = id
        · rw [same]; exact seen
        · exact (others a same).mpr h
      have next_closed : Closed inputsOf target open_ next := by
        refine ⟨fun h => closed.missed ((others _ (Ne.symm not_target)).mp h),
          ?_⟩
        intro a h
        by_cases known : objects.seen a
        · rcases closed.inputs a known with there | there | there
          · exact .inl ((once a).mpr (.inl there))
          · exact .inr (.inl there)
          · exact .inr (.inr fun b hb => grows b (there b hb))
        · have same : a = id := Classical.byContradiction fun other =>
            known ((others a other).mp h)
          subst same
          exact .inl ((once a).mpr (.inr ⟨rfl, known⟩))
      obtain ⟨h1, h2, h3⟩ := ih _ _ e next_closed
      refine ⟨h1, fun a h => h2 a (grows a h), ?_⟩
      intro b hb
      rcases List.mem_cons.mp hb with rfl | hb
      · exact h2 _ seen
      · exact h3 b hb

private theorem search_closed (facts : code.Facts) (turns : Nat) :
    ∀ objects, code.search inputsOf target turns objects = some false →
      Closed inputsOf target (fun _ => False) objects →
      ∃ all : Id → Prop, (∀ a, objects.seen a → all a) ∧ ¬all target ∧
        ∀ a, all a → ∀ b ∈ inputsOf a, all b := by
  induction turns with
  | zero => intro _ e; simp [ComeUponCode.search] at e
  | succ turns ih =>
    intro objects e closed
    unfold ComeUponCode.search at e
    split at e
    · rename_i none
      refine ⟨objects.seen, fun _ h => h, closed.missed, ?_⟩
      intro a h
      rcases closed.inputs a h with there | there | there
      · simp [none] at there
      · exact there.elim
      · exact there
    · rename_i next later order
      split at e
      · simp at e
      · rename_i after come
        have opened : Closed inputsOf target (fun a => a = next)
            { objects with later := later } := by
          refine ⟨closed.missed, fun a h => ?_⟩
          rcases closed.inputs a h with there | there | there
          · rw [order] at there
            rcases List.mem_cons.mp there with same | there
            · exact .inr (.inl same)
            · exact .inl there
          · exact there.elim
          · exact .inr (.inr there)
        obtain ⟨h1, h2, h3⟩ := all_closed facts _ _ _ _ come opened
        have closed' : Closed inputsOf target (fun _ => False) after := by
          refine ⟨h1.missed, fun a h => ?_⟩
          rcases h1.inputs a h with there | there | there
          · exact .inl there
          · subst there; exact .inr (.inr h3)
          · exact .inr (.inr there)
        obtain ⟨all, g1, g2⟩ := ih _ e closed'
        exact ⟨all, fun a h => g1 a (h2 a h), g2⟩

/-- **What the search does not find is not there.** -/
theorem reaches_not (facts : code.Facts) (turns : Nat) (from_ : List Id)
    (e : code.reaches inputsOf turns from_ target = some false) :
    ∀ id ∈ from_, ¬Leads inputsOf id target := by
  unfold ComeUponCode.reaches at e
  split at e
  · simp at e
  · rename_i objects come
    obtain ⟨h1, _, h3⟩ := all_closed (inputsOf := inputsOf) facts
      (fun _ => False) _ _ _ come ⟨by simp, by simp⟩
    obtain ⟨all, g1, g2, g3⟩ := search_closed facts _ _ e h1
    have stays : ∀ a b, Leads inputsOf a b → all a → all b := by
      intro a b leads
      induction leads with
      | here => exact fun h => h
      | input there _ ih => exact fun h => ih (g3 _ h _ there)
    exact fun id there leads => g2 (stays _ _ leads (g1 _ (h3 id there)))

end Proof

open Classical in
/-- ComeUpon of reach_step.h, with SeenObjects of reach.cc. -/
noncomputable def comeUpon : ComeUponCode := fun objects id target =>
  if id = target then (true, objects)
  else if objects.seen id then (false, objects)
  else (false,
    { seen := fun a => a = id ∨ objects.seen a, later := id :: objects.later })

/-- The facts do not contradict each other: the code as written has them. -/
theorem comeUpon_facts : comeUpon.Facts := by
  constructor <;> intro objects id target <;> unfold comeUpon <;> split <;>
    (try split) <;> simp_all [or_comm]

end Refold
