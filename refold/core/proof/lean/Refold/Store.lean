-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Gate
import Refold.Reach
/-!
A store of any number of objects, with recipes on recipes to any depth
(refold/store.h and store.cc).

Proved: whatever is put, committed, restored, removed and undone, in any order and any
number of times, each object that the store could make it still can, with the
same bytes.

The steps below are written from store.cc by hand. Each names what the code
checks before it writes, and takes for granted that

- a function stays in the program, and gives the same bytes each time it gets the
  same inputs;
- the disk keeps what was synced, and a file is written whole or not at all: so there is no damage here, no repair of it by Put, Restore or Verify, and no
  hashes to find it with (HashTree.lean);
- two contents of one id are the same, where only ids are compared;
- an object that Get gives again (KeptObjects) has the bytes that it would make
  now: each call that changes the store forgets them all first, and again at its
  end;
- a file outside the store that was located (Store::Locate) stays as it is and
  where it is. Its bytes are then `bytes` here, as if they were put: what Get
  answers for one that is gone or changed is not here;
- there is memory enough for all that lies under an object, which store.cc does
  not limit yet. How many files are open it does limit (refold/file_pool.h);
- what an object is made from may be opened later than the object, when it is
  first read (Store::LateInput). It is then what Get answers after the steps
  that came between, which is the same, as is proved here.

It says what Get answers after a step, not that an object which Get gave before
RemoveStored can still be read.
-/
namespace Refold

abbrev Content := List UInt8

/-- The function with its parameters, and its inputs. -/
structure Recipe where
  function : List Content → Option Content
  inputs : List Id

/-- An object may have both. -/
structure Store where
  bytes : Id → Option Content
  recipe : Id → Option Recipe

/-- What Reaches is given. -/
def Store.inputsOf (store : Store) (id : Id) : List Id :=
  match store.recipe id with
  | none => []
  | some recipe => recipe.inputs

mutual
/-- Get answers `content` for `id`: from its own bytes if they are there, and
otherwise by its recipe. -/
inductive Gets (store : Store) : Id → Content → Prop where
  | stored {id content} : store.bytes id = some content →
    Gets store id content
  | derived {id recipe contents content} : store.bytes id = none →
    store.recipe id = some recipe → GetsAll store recipe.inputs contents →
    recipe.function contents = some content → Gets store id content
inductive GetsAll (store : Store) : List Id → List Content → Prop where
  | nil : GetsAll store [] []
  | cons {id content ids contents} : Gets store id content →
    GetsAll store ids contents →
    GetsAll store (id :: ids) (content :: contents)
end

/-- Make, or a read of Served, answers `content` for the recipe. -/
def Makes (store : Store) (recipe : Recipe) (content : Content) : Prop :=
  ∃ contents, GetsAll store recipe.inputs contents ∧
    recipe.function contents = some content

/-- The gate said `same` for two objects with these bytes. -/
def Passed (gate : GateCode) (first second : Content) : Prop :=
  ∃ half, ∃ one other : Object, one.Has first ∧ other.Has second ∧
    gate.compare half one other = .same

def Store.withBytes (store : Store) (id : Id) (bytes : Option Content) :
    Store :=
  { store with bytes := fun other => if other = id then bytes
      else store.bytes other }

def Store.withRecipe (store : Store) (id : Id) (recipe : Option Recipe) :
    Store :=
  { store with recipe := fun other => if other = id then recipe
      else store.recipe other }

/-- What changes a store. -/
inductive Step (gate : GateCode) (search : ComeUponCode) :
    Store → Store → Prop where
  /-- Put, and Locate. `known`: what the store has by this id already is the same. -/
  | put {store id content} (known : ∀ old, Gets store id old → old = content) :
    Step gate search store (store.withBytes id (some content))
  /-- One recipe of a Commit. A plan is several, each checked with those before
  it in place, and written in that order: so a crash leaves some of these steps
  and not another store. `known` is the comparison with what Get answers. -/
  | commit {store id recipe content turns}
    (noCircle : search.reaches store.inputsOf turns recipe.inputs id =
      some false)
    (makes : Makes store recipe content)
    (known : ∀ old, Gets store id old → Passed gate old content) :
    Step gate search store (store.withRecipe id (some recipe))
  /-- Restore. It fails where it meets the object itself: it makes the
  inputs as if the store had nothing of it. `known`: both have the id. -/
  | restore {store id recipe content} (has : store.recipe id = some recipe)
    (makes : Makes ((store.withBytes id none).withRecipe id none) recipe content)
    (known : ∀ old, Gets store id old → old = content) :
    Step gate search store (store.withBytes id (some content))
  /-- RemoveStored. -/
  | removeStored {store id recipe content stored}
    (has : store.recipe id = some recipe)
    (makes : Makes ((store.withBytes id none).withRecipe id none) recipe content)
    (was : store.bytes id = some stored) (passed : Passed gate stored content) :
    Step gate search store (store.withBytes id none)
  /-- KeepOnlyBytes, and with it Undo of an object whose bytes are stored. One
  that has only a former recipe gets it back by `commit`. -/
  | undo {store id stored} (was : store.bytes id = some stored) :
    Step gate search store (store.withRecipe id none)

/-- Any number of steps. -/
inductive Steps (gate : GateCode) (search : ComeUponCode) :
    Store → Store → Prop where
  | none {store} : Steps gate search store store
  | more {first second third} : Steps gate search first second →
    Step gate search second third → Steps gate search first third

section Proof

variable {gate : GateCode} {search : ComeUponCode}

private theorem passed_same (facts : gate.Facts) {first second : Content}
    (passed : Passed gate first second) : first = second := by
  obtain ⟨half, _, _, one, other, same⟩ := passed
  exact compare_same facts one other half same

/-- If one object is still answered as it was, and all others have what they
had, then all are answered as they were. -/
private theorem keeps {before after : Store} (id : Id)
    (self : ∀ content, Gets before id content → Gets after id content)
    (bytes : ∀ other, other ≠ id → after.bytes other = before.bytes other)
    (recipe : ∀ other, other ≠ id → after.recipe other = before.recipe other)
    {other : Id} {content : Content} (h : Gets before other content) :
    Gets after other content := by
  refine Gets.rec
    (motive_1 := fun other content _ => Gets after other content)
    (motive_2 := fun others contents _ => GetsAll after others contents)
    ?_ ?_ ?_ ?_ h
  · intro other content e
    by_cases it : other = id
    · subst it; exact self _ (.stored e)
    · exact .stored ((bytes _ it).trans e)
  · intro other made contents content none e all result ih
    by_cases it : other = id
    · subst it; exact self _ (.derived none e all result)
    · exact .derived ((bytes _ it).trans none) ((recipe _ it).trans e) ih result
  · exact .nil
  · intro _ _ _ _ _ _ one all; exact .cons one all

/-- What does not lead to an object does not notice a change of its recipe. -/
private theorem apart {before after : Store} (id : Id)
    (bytes : ∀ other, after.bytes other = before.bytes other)
    (recipe : ∀ other, other ≠ id → after.recipe other = before.recipe other)
    {ids : List Id} {contents : List Content}
    (h : GetsAll before ids contents)
    (missed : ∀ other ∈ ids, ¬Leads before.inputsOf other id) :
    GetsAll after ids contents := by
  refine GetsAll.rec
    (motive_1 := fun other content _ => ¬Leads before.inputsOf other id →
      Gets after other content)
    (motive_2 := fun others contents _ =>
      (∀ other ∈ others, ¬Leads before.inputsOf other id) →
      GetsAll after others contents)
    ?_ ?_ ?_ ?_ h missed
  · intro other content e _; exact .stored ((bytes _).trans e)
  · intro other made contents content none e _ result ih missed
    have it : other ≠ id := fun same => missed (same ▸ .here)
    refine .derived ((bytes _).trans none) ((recipe _ it).trans e) (ih ?_) result
    intro input there leads
    exact missed (.input (by simpa [Store.inputsOf, e] using there) leads)
  · intro _; exact .nil
  · intro _ _ _ _ _ _ one all missed
    exact .cons (one (missed _ (by simp)))
      (all fun other there => missed other (by simp [there]))

/-- What is made as if the store had nothing of an object is made the same with
whatever it has of it. -/
private theorem without {without_ after : Store} (id : Id)
    (nothing : without_.bytes id = none ∧ without_.recipe id = none)
    (bytes : ∀ other, other ≠ id → after.bytes other = without_.bytes other)
    (recipe : ∀ other, other ≠ id →
      after.recipe other = without_.recipe other)
    {ids : List Id} {contents : List Content}
    (h : GetsAll without_ ids contents) : GetsAll after ids contents := by
  refine GetsAll.rec
    (motive_1 := fun other content _ => Gets after other content)
    (motive_2 := fun others contents _ => GetsAll after others contents)
    ?_ ?_ ?_ ?_ h
  · intro other content e
    have it : other ≠ id := by rintro rfl; simp [nothing.1] at e
    exact .stored ((bytes _ it).trans e)
  · intro other made contents content none e _ result ih
    have it : other ≠ id := by rintro rfl; simp [nothing.2] at e
    exact .derived ((bytes _ it).trans none) ((recipe _ it).trans e) ih result
  · exact .nil
  · intro _ _ _ _ _ _ one all; exact .cons one all

/-- **What a commit takes is there:** the store answers the object with the bytes
of the original, with which the gate compared what the recipe made. -/
theorem commit_makes (gateFacts : gate.Facts) (searchFacts : search.Facts)
    {store : Store} {id : Id} {recipe : Recipe} {content : Content}
    {turns : Nat}
    (noCircle : search.reaches store.inputsOf turns recipe.inputs id =
      some false)
    (makes : Makes store recipe content)
    (known : ∀ old, Gets store id old → Passed gate old content)
    {original : Content} (passed : Passed gate original content) :
    Gets (store.withRecipe id (some recipe)) id original := by
  rw [passed_same gateFacts passed]
  cases stored : store.bytes id with
  | some kept =>
    rw [← passed_same gateFacts (known kept (.stored stored))]
    exact .stored stored
  | none =>
    obtain ⟨contents, all, result⟩ := makes
    refine .derived (recipe := recipe) stored (by simp [Store.withRecipe])
      ?_ result
    exact apart (before := store)
      (after := store.withRecipe id (some recipe)) id (fun _ => rfl)
      (fun _ it => by simp [Store.withRecipe, it]) all
      (reaches_not searchFacts turns _ noCircle)

/-- **One step changes no object.** -/
theorem step_keeps (gateFacts : gate.Facts) (searchFacts : search.Facts)
    {before after : Store} (step : Step gate search before after) {other : Id}
    {bytes : Content} (h : Gets before other bytes) :
    Gets after other bytes := by
  cases step with
  | @put id content known =>
    refine keeps (before := before)
      (after := before.withBytes id (some content)) id ?_
      (fun _ it => by simp [Store.withBytes, it])
      (fun _ _ => rfl) h
    intro old gets
    exact .stored (by simp [Store.withBytes, known old gets])
  | @commit id recipe content turns noCircle makes known =>
    refine keeps (before := before)
      (after := before.withRecipe id (some recipe)) id ?_ (fun _ _ => rfl)
      (fun _ it => by simp [Store.withRecipe, it]) h
    intro old gets
    exact commit_makes gateFacts searchFacts noCircle makes known
      (known old gets)
  | @restore id recipe content has makes known =>
    refine keeps (before := before)
      (after := before.withBytes id (some content)) id ?_
      (fun _ it => by simp [Store.withBytes, it])
      (fun _ _ => rfl) h
    intro old gets
    exact .stored (by simp [Store.withBytes, known old gets])
  | @removeStored id recipe content stored has makes was passed =>
    refine keeps (before := before)
      (after := before.withBytes id none) id ?_
      (fun _ it => by simp [Store.withBytes, it])
      (fun _ _ => rfl) h
    intro old gets
    have same := passed_same gateFacts passed
    subst same
    have : old = stored := by
      cases gets with
      | stored e => rw [was] at e; simpa using e.symm
      | derived none => simp [was] at none
    subst this
    obtain ⟨contents, all, result⟩ := makes
    refine .derived (recipe := recipe) (by simp [Store.withBytes]) has ?_ result
    exact without (without_ := (before.withBytes id none).withRecipe id none)
      (after := before.withBytes id none) id
      (by simp [Store.withBytes, Store.withRecipe])
      (fun _ it => by simp [Store.withBytes, Store.withRecipe, it])
      (fun _ it => by simp [Store.withBytes, Store.withRecipe, it]) all
  | @undo id stored was =>
    refine keeps (before := before)
      (after := before.withRecipe id none) id ?_ (fun _ _ => rfl)
      (fun _ it => by simp [Store.withRecipe, it]) h
    intro old gets
    cases gets with
    | stored e => exact .stored e
    | derived none => simp [was] at none

/-- **Nothing is lost:** after any number of steps, the store answers each object
that it answered before, with the bytes that it had. -/
theorem nothing_is_lost (gateFacts : gate.Facts) (searchFacts : search.Facts)
    {before after : Store} (steps : Steps gate search before after) {id : Id}
    {content : Content} (h : Gets before id content) : Gets after id content := by
  induction steps with
  | none => exact h
  | more _ last ih => exact step_keeps gateFacts searchFacts last ih

/-- An object has one content. -/
theorem gets_once {store : Store} {id : Id} {first second : Content}
    (h : Gets store id first) : Gets store id second → first = second := by
  refine Gets.rec
    (motive_1 := fun id first _ => ∀ second, Gets store id second →
      first = second)
    (motive_2 := fun ids first _ => ∀ second, GetsAll store ids second →
      first = second)
    ?_ ?_ ?_ ?_ h second
  · intro id content e second h
    cases h with
    | stored e' => rw [e] at e'; simpa using e'
    | derived none => simp [e] at none
  · intro id recipe contents content none e _ result ih second h
    cases h with
    | stored e' => simp [none] at e'
    | derived _ e' all result' =>
      rw [e] at e'
      simp only [Option.some.injEq] at e'
      subst e'
      rw [← ih _ all, result] at result'
      simpa using result'
  · intro second h; cases h; rfl
  · intro id content ids contents _ _ ih ihs second h
    cases h with
    | cons one all => rw [ih _ one, ihs _ all]

end Proof

end Refold
