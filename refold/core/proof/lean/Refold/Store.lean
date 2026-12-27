-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Gate
/-!
Recipes on recipes, to any depth (DESIGN.md, "Recursion").

This is a proof about the design: refold/store.cc was written beside it, and
nothing here is tied to code but the gate. A store gives each object either its bytes or a
recipe: a function and the objects it takes. Proved: replacing a stored object
by a recipe that gives the same bytes changes no object, whatever is built on
it, however often that is done; an object that `Rebuilds` is in no circle; and
removing what nothing needs changes nothing that is kept.

`Rebuilds` asks that each input rebuilds too. The gate does not show that: a
function that never reads an input passes it though the input is missing, or in a
circle, or cannot be rebuilt itself. The store has to check, before a commit,
that every input of a recipe is there, that none leads back, and that each
derived object that the plan adds was itself rebuilt in full without an error.
-/
namespace Refold

abbrev Id := Nat
abbrev Content := List UInt8

inductive Node where
  | stored (content : Content)
  | derived (function : List Content → Option Content) (inputs : List Id)

/-- What there is. An object that is not there has no node. -/
abbrev Store := Id → Option Node

mutual
/-- The object `id` can be rebuilt, in finitely many steps, and is `content`. -/
inductive Rebuilds (store : Store) : Id → Content → Prop where
  | stored {id content} : store id = some (.stored content) →
    Rebuilds store id content
  | derived {id function inputs contents content} :
    store id = some (.derived function inputs) →
    RebuildsAll store inputs contents → function contents = some content →
    Rebuilds store id content
inductive RebuildsAll (store : Store) : List Id → List Content → Prop where
  | nil : RebuildsAll store [] []
  | cons {id content ids contents} : Rebuilds store id content →
    RebuildsAll store ids contents →
    RebuildsAll store (id :: ids) (content :: contents)
end

/-- `Below store a b`: `a` is an input of `b`'s recipe, or of one of its inputs,
and so on. -/
inductive Below (store : Store) : Id → Id → Prop where
  | input {a b function inputs} : store b = some (.derived function inputs) →
    a ∈ inputs → Below store a b
  | trans {a b c} : Below store a b → Below store b c → Below store a c

/-- An object has one content. -/
theorem rebuilds_once {store : Store} {id : Id} {first second : Content}
    (h : Rebuilds store id first) : Rebuilds store id second →
      first = second := by
  refine Rebuilds.rec
    (motive_1 := fun id first _ => ∀ second, Rebuilds store id second →
      first = second)
    (motive_2 := fun ids first _ => ∀ second, RebuildsAll store ids second →
      first = second)
    ?_ ?_ ?_ ?_ h second
  · intro id content e second h
    cases h with
    | stored e' => rw [e] at e'; simpa using e'
    | derived e' => rw [e] at e'; simp at e'
  · intro id function inputs contents content e _ result ih second h
    cases h with
    | stored e' => rw [e] at e'; simp at e'
    | derived e' all result' =>
      rw [e] at e'
      simp only [Option.some.injEq, Node.derived.injEq] at e'
      obtain ⟨rfl, rfl⟩ := e'
      rw [← ih _ all, result] at result'
      simpa using result'
  · intro second h; cases h; rfl
  · intro id content ids contents _ _ ih ihs second h
    cases h with
    | cons one all => rw [ih _ one, ihs _ all]

/-- A commit: `id` was stored and gets a recipe. The objects that the plan adds
are new; every other object keeps its node. -/
structure Commit (before after : Store) (id : Id) (content : Content) :
    Prop where
  was : before id = some (.stored content)
  others : ∀ other node, other ≠ id → before other = some node →
    after other = some node
  /-- That it rebuilds is for the store to check, that it is `content` is for
  the gate. -/
  same : Rebuilds after id content

/-- **A commit changes no object,** at any height over the one it replaces. -/
theorem commit_keeps {before after : Store} {id : Id} {content : Content}
    (commit : Commit before after id content) {other : Id} {bytes : Content}
    (h : Rebuilds before other bytes) : Rebuilds after other bytes := by
  refine Rebuilds.rec
    (motive_1 := fun other bytes _ => Rebuilds after other bytes)
    (motive_2 := fun others all _ => RebuildsAll after others all)
    ?_ ?_ ?_ ?_ h
  · intro other bytes e
    by_cases it : other = id
    · subst it
      have : content = bytes := by
        have := commit.was
        rw [e] at this
        simpa using this.symm
      rw [← this]
      exact commit.same
    · exact .stored (commit.others _ _ it e)
  · intro other function inputs contents bytes e _ result ih
    have : other ≠ id := by
      intro it
      subst it
      have := commit.was
      rw [e] at this
      simp at this
    exact .derived (commit.others _ _ this e) ih result
  · exact .nil
  · intro _ _ _ _ _ _ one all; exact .cons one all

/-- Removing objects, as garbage collection does: what is left has the node it
had. -/
def Removal (before after : Store) : Prop :=
  ∀ id node, after id = some node → before id = some node

/-- What is kept is what it was: a removal may take an object away, but cannot
make another of it. -/
theorem removal_keeps {before after : Store} (removal : Removal before after)
    {id : Id} {content : Content} (h : Rebuilds after id content) :
    Rebuilds before id content := by
  refine Rebuilds.rec
    (motive_1 := fun id content _ => Rebuilds before id content)
    (motive_2 := fun ids all _ => RebuildsAll before ids all)
    ?_ ?_ ?_ ?_ h
  · intro id content e; exact .stored (removal _ _ e)
  · intro id function inputs contents content e _ result ih
    exact .derived (removal _ _ e) ih result
  · exact .nil
  · intro _ _ _ _ _ _ one all; exact .cons one all

/-- **Removing what an object does not need leaves it whole.** -/
theorem removal_spares {before after : Store} {root : Id} {content : Content}
    (self : after root = before root)
    (needed : ∀ id, Below before id root → after id = before id)
    (h : Rebuilds before root content) : Rebuilds after root content := by
  refine Rebuilds.rec
    (motive_1 := fun id content _ => after id = before id →
      (∀ below, Below before below id → after below = before below) →
      Rebuilds after id content)
    (motive_2 := fun ids all _ => (∀ id ∈ ids, after id = before id ∧
      ∀ below, Below before below id → after below = before below) →
      RebuildsAll after ids all)
    ?_ ?_ ?_ ?_ h self needed
  · intro id content e self _; exact .stored (self.trans e)
  · intro id function inputs contents content e _ result ih self needed
    refine .derived (self.trans e) (ih ?_) result
    intro input there
    exact ⟨needed _ (.input e there),
      fun below h => needed _ (.trans h (.input e there))⟩
  · intro _; exact .nil
  · intro id _ ids _ _ _ one all h
    exact .cons (one (h id (by simp)).1 (h id (by simp)).2)
      (all fun other there => h other (by simp [there]))

/-- **What rebuilds, with all its inputs, is not made of itself.** -/
theorem no_circle {store : Store} {id : Id} {content : Content}
    (h : Rebuilds store id content) : ¬ Below store id id := by
  have grounded : Acc (Below store) id := by
    refine Rebuilds.rec
      (motive_1 := fun id _ _ => Acc (Below store) id)
      (motive_2 := fun ids _ _ => ∀ id ∈ ids, Acc (Below store) id)
      ?_ ?_ ?_ ?_ h
    · intro id content e
      constructor
      intro below under
      exfalso
      have : ∀ a b, Below store a b → ∃ function inputs,
          store b = some (.derived function inputs) := by
        intro a b h
        induction h with
        | input e _ => exact ⟨_, _, e⟩
        | trans _ _ _ ih => exact ih
      obtain ⟨_, _, e'⟩ := this _ _ under
      rw [e] at e'
      simp at e'
    · intro id function inputs contents content e _ _ ih
      constructor
      intro below under
      have : ∀ a b, Below store a b → b = id →
          a ∈ inputs ∨ ∃ input ∈ inputs, Below store a input := by
        intro a b h
        induction h with
        | input e' there =>
          intro same
          subst same
          rw [e] at e'
          simp only [Option.some.injEq, Node.derived.injEq] at e'
          obtain ⟨_, rfl⟩ := e'
          exact .inl there
        | trans first _ _ ih =>
          intro same
          rcases ih same with there | ⟨input, there, under⟩
          · exact .inr ⟨_, there, first⟩
          · exact .inr ⟨input, there, .trans first under⟩
      rcases this _ _ under rfl with there | ⟨input, there, under⟩
      · exact ih _ there
      · exact (ih _ there).inv under
    · simp
    · intro id _ ids _ _ _ one all other there
      rcases List.mem_cons.mp there with rfl | there
      · exact one
      · exact all _ there
  intro circle
  clear h
  induction grounded with
  | intro id _ ih => exact ih id circle circle

/-- One conversion, as the design has it: the store has checked that the object
rebuilds, to whatever bytes; it is read as it was and as it is rebuilt, and the
gate says `same`. -/
structure Conversion (gate : GateCode) (before after : Store) : Prop where
  passed : ∃ id content rebuilt half, ∃ old new : Object,
    before id = some (.stored content) ∧ old.Has content ∧
    Rebuilds after id rebuilt ∧ new.Has rebuilt ∧
    gate.compare half old new = .same ∧
    ∀ other node, other ≠ id → before other = some node →
      after other = some node

/-- Conversions, any number of them. -/
inductive Conversions (gate : GateCode) : Store → Store → Prop where
  | none {store} : Conversions gate store store
  | more {first second third} : Conversions gate first second →
    Conversion gate second third → Conversions gate first third

/-- **Nothing is lost:** after any number of conversions, of any objects, each
object that could be rebuilt before still is, and has the bytes it had. -/
theorem nothing_is_lost {gate : GateCode} (facts : gate.Facts)
    {before after : Store} (conversions : Conversions gate before after)
    {id : Id} {content : Content} (h : Rebuilds before id content) :
    Rebuilds after id content := by
  induction conversions with
  | none => exact h
  | more _ last ih =>
    obtain ⟨replaced, old, rebuilt, half, _, _, was, hasOld, now, hasNew,
      passed, others⟩ := last.passed
    have same := compare_same facts hasOld hasNew half passed
    subst same
    exact commit_keeps ⟨was, others, now⟩ ih

end Refold
