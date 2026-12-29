-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/-!
What a read of an object costs, through all the layers that it is made in
(refold/read_time.h, and DESIGN.md, "Constant cost").

Proved:

- `cost_is_constant`: if no part of any object takes more than some work of its
  own, and none needs more than some parts of others, then one number bounds each
  read, whatever the objects and however large they are. It depends on how many
  layers there are. A part that several others need may be made for each of them.
- `calculated_is_enough`: a read is over no later than `seconds()` in read_time.cc
  says, if none of its parts takes longer or needs others than were calculated. It
  does not matter in which order the cores make the parts, if none waits while there
  is one to make.

Taken for granted:

- What a part takes and needs. read_time_test counts it for the parts that
  refold/form_works.h has steps for. The functions that only pass bytes on have none
  there: what they take, some tenths of a second at most, is not in the calculation.
- For `calculated_is_enough`, that a part which was made for one other is still there
  for the next (`made_` in read_time.cc).
- For `cost_is_constant`, that the parts have a largest size. The versions of
  `unpack`, `unrar` and `unrar4` without checkpoints have none, and it does not hold
  for them. What is calculated for them grows with the object, and so refold does not
  store them where that is too slow.
-/
namespace Refold

/-- A part of an object: which object, and which part. -/
abbrev Part := Nat × Nat

/-- What it takes to make a part, beside the parts that it is made from. -/
abbrev Own := Part → Nat
/-- The parts that it is made from. None if it is stored as it is. -/
abbrev Uses := Part → List Part

/-- All that a read of the part does, through `layers` layers. -/
def cost (own : Own) (uses : Uses) : (layers : Nat) → Part → Nat
  | 0, _ => 0
  | layers + 1, part =>
    own part + ((uses part).map (cost own uses layers)).sum

/-- No more than `layers` parts lie under each other. -/
def Within (uses : Uses) : (layers : Nat) → Part → Prop
  | 0, _ => False
  | layers + 1, part => ∀ used ∈ uses part, Within uses layers used

/-- How many parts there may be in so many layers if one needs `most`. -/
def mostParts (most : Nat) : (layers : Nat) → Nat
  | 0 => 0
  | layers + 1 => 1 + most * mostParts most layers

private theorem sum_le {α} (list : List α) (first second : α → Nat)
    (le : ∀ x ∈ list, first x ≤ second x) :
    (list.map first).sum ≤ (list.map second).sum := by
  induction list with
  | nil => simp
  | cons x list ih =>
    simp only [List.map_cons, List.sum_cons]
    have one := le x (by simp)
    have others := ih fun y there => le y (by simp [there])
    omega

private theorem sum_const {α} (list : List α) (most : Nat) :
    (list.map fun _ => most).sum = list.length * most := by
  induction list with
  | nil => simp
  | cons _ list ih =>
    simp only [List.map_cons, List.sum_cons, List.length_cons, ih,
      Nat.succ_mul]
    omega

/-- `cost` stops at no layer that there is: more of them change nothing. -/
theorem cost_is_whole (own : Own) (uses : Uses) (more : Nat) :
    ∀ (layers : Nat) (part : Part), Within uses layers part →
      cost own uses (layers + more) part = cost own uses layers part := by
  intro layers
  induction layers with
  | zero => intro _ within; exact within.elim
  | succ layers ih =>
    intro part within
    rw [Nat.succ_add]
    simp only [cost]
    congr 2
    exact List.map_congr_left fun used there => ih used (within used there)

/-- **A read costs constant work.** The bound is chosen before the objects are:
only what one part takes and needs, and the layers, are in it. -/
theorem cost_is_constant (work parts layers : Nat) :
    ∃ bound, ∀ (own : Own) (uses : Uses),
      (∀ part, own part ≤ work) → (∀ part, (uses part).length ≤ parts) →
      ∀ part, cost own uses layers part ≤ bound := by
  refine ⟨work * mostParts parts layers, ?_⟩
  intro own uses little few
  induction layers with
  | zero => intro _; simp [cost]
  | succ layers ih =>
    intro part
    have below := sum_le (uses part) (cost own uses layers)
      (fun _ => work * mostParts parts layers) fun used _ => ih used
    rw [sum_const] at below
    have few := Nat.mul_le_mul_right (work * mostParts parts layers) (few part)
    have little := little part
    simp only [cost, mostParts, Nat.mul_add, Nat.mul_one]
    rw [Nat.mul_left_comm work parts]
    omega

/-! ### Several cores -/

/-- The parts of a read, from 0 on: how much each has left to do. -/
abbrev Left := Nat → Nat
/-- The parts that have to be made before one begins: those that it needs itself,
those of the calls before the one that asks for it, and in that call those before
it if one of them is made alone (`is_alone`). Of several that ask for it, it is the
one that is thought to ask first. To open an object is no part: what that needs is
waited for instead. -/
abbrev Waits := Nat → List Nat

/-- Of all `parts`. `work_` in read_time.cc, at first. -/
def Left.total (left : Left) : (parts : Nat) → Nat
  | 0 => 0
  | parts + 1 => left.total parts + left parts

/-- How many of the parts got one step further. -/
def busy (next : Left) (left : Left) : (parts : Nat) → Nat
  | 0 => 0
  | parts + 1 => busy next left parts + (left parts - next parts)

/-- It is done after `ticks`, in each of which a core does one step of a part. In
each, all cores had something to do, or every part got on that waits for no other.
Others may too: a part may be needed by one that asks for it sooner. -/
inductive Takes (cores : Nat) (waits : Waits) (parts : Nat) :
    (ticks : Nat) → Left → Prop where
  | done {left} : left.total parts = 0 → Takes cores waits parts 0 left
  | more {ticks left next} : left.total parts ≠ 0 →
    (∀ part, next part = left part ∨ next part + 1 = left part) →
    (busy next left parts = cores ∨ ∀ part < parts, left part ≠ 0 →
      (∀ other ∈ waits part, left other = 0) → next part + 1 = left part) →
    Takes cores waits parts ticks next → Takes cores waits parts (ticks + 1) left

/-- `at_ part` is late enough for the part to be done with as many cores as there
are parts, and `finish` for all: `at` of each Done in read_time.cc, and `end_`. -/
def Ends (waits : Waits) (parts : Nat) (left : Left) (at_ : Nat → Nat)
    (finish : Nat) : Prop :=
  ∀ part < parts, at_ part ≤ finish ∧ left part ≤ at_ part ∧
    ∀ other ∈ waits part, at_ other + left part ≤ at_ part

private theorem total_step (parts : Nat) {left next : Left}
    (step : ∀ part, next part = left part ∨ next part + 1 = left part) :
    left.total parts = next.total parts + busy next left parts := by
  induction parts with
  | zero => rfl
  | succ parts ih =>
    have := step parts
    simp only [Left.total, busy]
    omega

private theorem total_le (parts : Nat) {left more : Left}
    (le : ∀ part, left part ≤ more part) :
    left.total parts ≤ more.total parts := by
  induction parts with
  | zero => exact Nat.le_refl _
  | succ parts ih =>
    have := le parts
    simp only [Left.total]
    omega

private theorem total_some {parts : Nat} {left : Left}
    (some : left.total parts ≠ 0) : ∃ part < parts, left part ≠ 0 := by
  induction parts with
  | zero => exact absurd rfl some
  | succ parts ih =>
    by_cases it : left parts = 0
    · have ⟨part, less, has⟩ := ih (by simp only [Left.total] at some; omega)
      exact ⟨part, by omega, has⟩
    · exact ⟨parts, by omega, it⟩

/-- The first part with something left waits for none. -/
private theorem one_is_ready {waits : Waits} {left : Left}
    (order : ∀ part, ∀ other ∈ waits part, other < part) :
    ∀ part, left part ≠ 0 →
      ∃ first ≤ part, left first ≠ 0 ∧ ∀ other ∈ waits first, left other = 0 := by
  intro part
  induction part using Nat.strongRecOn with
  | _ part ih =>
    intro some
    by_cases all : ∀ other ∈ waits part, left other = 0
    · exact ⟨part, Nat.le_refl _, some, all⟩
    · simp only [Classical.not_forall] at all
      obtain ⟨other, there, has⟩ := all
      have less := order part other there
      have ⟨first, le, found⟩ := ih other less has
      exact ⟨first, by omega, found⟩

private theorem busy_some {parts : Nat} {left next : Left} {part : Nat}
    (less : part < parts) (moved : next part + 1 = left part) :
    1 ≤ busy next left parts := by
  induction parts with
  | zero => omega
  | succ parts ih =>
    simp only [busy]
    by_cases it : part = parts
    · subst it; omega
    · have := ih (by omega); omega

private theorem greedy {cores ticks parts : Nat} {waits : Waits} {left : Left}
    (order : ∀ part, ∀ other ∈ waits part, other < part)
    (takes : Takes cores waits parts ticks left) (cores_some : 0 < cores) :
    ∀ (at_ : Nat → Nat) (finish : Nat), Ends waits parts left at_ finish →
      ticks * cores ≤ left.total parts + (cores - 1) * finish := by
  induction takes with
  | done => intro _ _ _; simp
  | @more ticks left next some step kept _ ih =>
    intro at_ finish ends
    have total := total_step parts step
    rw [Nat.succ_mul]
    rcases kept with all | all
    · have := ih at_ finish fun part less => by
        have ⟨last, own, others⟩ := ends part less
        have := step part
        refine ⟨last, by omega, fun other there => ?_⟩
        have := others other there
        omega
      omega
    · have ⟨one, one_less, one_some⟩ := total_some some
      have ⟨first, le, first_some, waits_none⟩ := one_is_ready order one one_some
      have moved := all first (by omega) first_some waits_none
      have busy_one := busy_some (show first < parts by omega) moved
      have first_ends := ends first (by omega)
      have := ih (fun part => at_ part - 1) (finish - 1) fun part less => by
        have ⟨last, own, others⟩ := ends part less
        have moves := step part
        -- One that did not get on, though it has something left, waits for one
        -- that is not done, and so ends a step after that at least.
        have late : next part ≤ at_ part - 1 := by
          by_cases still : next part + 1 = left part
          · omega
          · by_cases none : left part = 0
            · omega
            · have waiting : ¬∀ other ∈ waits part, left other = 0 :=
                fun ready => still (all part less none ready)
              simp only [Classical.not_forall] at waiting
              obtain ⟨other, there, has⟩ := waiting
              have before := others other there
              have other_ends :=
                (ends other (by have := order part other there; omega)).2.1
              omega
        refine ⟨Nat.sub_le_sub_right last 1, late, fun other there => ?_⟩
        have := others other there
        show at_ other - 1 + next part ≤ at_ part - 1
        omega
      have finish_some : finish = finish - 1 + 1 := by omega
      rw [finish_some, Nat.mul_add, Nat.mul_one]
      omega

/-- **What is calculated is enough** (Graham, 1969), for whatever takes no more and
waits for no others than was calculated. The right side is `seconds()` in
read_time.cc, times the cores: finish + (work - finish) / cores. -/
theorem calculated_is_enough {cores ticks parts finish : Nat}
    {own calculated : Left} {waits noted : Waits} {at_ : Nat → Nat}
    (cores_some : 0 < cores)
    (order : ∀ part, ∀ other ∈ waits part, other < part)
    (less : ∀ part, own part ≤ calculated part)
    (fewer : ∀ part, ∀ other ∈ waits part, other ∈ noted part)
    (ends : Ends noted parts calculated at_ finish)
    (takes : Takes cores waits parts ticks own) :
    ticks * cores ≤ calculated.total parts + (cores - 1) * finish := by
  have := greedy order takes cores_some at_ finish fun part there => by
    have ⟨last, whole, others⟩ := ends part there
    have := less part
    refine ⟨last, by omega, fun other waited => ?_⟩
    have := others other (fewer part other waited)
    omega
  have := total_le parts less
  omega

end Refold
