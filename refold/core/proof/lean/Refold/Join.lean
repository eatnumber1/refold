-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Gate
/-!
Any number of objects put one after another (Join, refold/core/join.h and
join.cc).

The `Facts` say what crux-llvm proves of the C++, check by check
(refold/core/proof/join_proof.cc and find_part_proof.cc). Proved: the object
that `join` answers has the bytes of its parts, one after another, for a read of
any range; and if no read of a part fails, none of the whole does, so its loop
never asks for a part that is not there.

By hand: that the facts say what the proofs check, and that `findPart`,
`readParts` and `join` are the loops of join.cc.
-/
namespace Refold

/-! ### The search for a part -/

structure PartRange where
  first : Nat
  last : Nat

/-- `Middle` and `Narrow` of join.cc. -/
structure SearchCode where
  middle : PartRange → Nat
  narrow : PartRange → (middleEndsBeyondOffset : Bool) → PartRange

/-- `Invariant` of find_part_proof.cc. -/
def SearchInvariant (range : PartRange) (answer : Nat) : Prop :=
  range.first ≤ answer ∧ answer ≤ range.last

/-- What crux-llvm shows of them, for a range that is not empty; each field has
the name of its check. -/
structure SearchCode.Facts (code : SearchCode) : Prop where
  middle : ∀ range, range.last < limit → range.first < range.last →
    range.first ≤ code.middle range ∧ code.middle range < range.last
  step : ∀ range answer, range.last < limit → range.first < range.last →
    SearchInvariant range answer →
    SearchInvariant
      (code.narrow range (decide (answer ≤ code.middle range))) answer ∧
    (code.narrow range (decide (answer ≤ code.middle range))).last ≤ range.last
  shorter : ∀ range answer, range.last < limit → range.first < range.last →
    SearchInvariant range answer →
    (code.narrow range (decide (answer ≤ code.middle range))).last -
        (code.narrow range (decide (answer ≤ code.middle range))).first <
      range.last - range.first

/-- The loop of FindPart, `turns` at most. -/
def SearchCode.search (code : SearchCode) (ends : List Nat) (offset : Nat) :
    (turns : Nat) → PartRange → Option Nat
  | 0, _ => none
  | turns + 1, range =>
    if range.first < range.last then
      match ends[code.middle range]? with
      | none => none
      | some ending =>
        code.search ends offset turns
          (code.narrow range (decide (offset < ending)))
    else some range.first

/-- FindPart. `none` is no answer of the C++: a turn too many or an end that is
not there. `findPart_answers` shows that neither happens. -/
def SearchCode.findPart (code : SearchCode) (ends : List Nat) (offset : Nat) :
    Option Nat :=
  code.search ends offset (ends.length + 1) { first := 0, last := ends.length }

/-! ### The read -/

structure JoinedRead where
  offset : Nat
  left : Nat

structure Turn where
  start : Nat
  count : Nat

/-- `JoinedRead::Step` in the part from `begin` to `end`. -/
abbrev ReadCode := JoinedRead → (begin ending : Nat) → Turn × JoinedRead

/-- `Invariant` of join_proof.cc, for a read of `count` bytes from `offset`: of
the byte `k` of the answer, `filled` says how often it was filled. -/
def ReadInvariant (read : JoinedRead) (offset count k filled : Nat) : Prop :=
  read.left ≤ count ∧ read.offset = offset + (count - read.left) ∧
  filled = if k < count - read.left then 1 else 0

/-- What the harness of join_proof.cc assumes of a turn. -/
structure ReadTurn (read : JoinedRead) (begin ending : Nat) : Prop where
  more : read.left ≠ 0
  fits : read.offset + read.left < limit
  begins : begin ≤ read.offset
  ends : read.offset ≤ ending
  whole : ending < limit

/-- What crux-llvm shows of a turn; each field has the name of its check. -/
structure ReadCode.Facts (code : ReadCode) : Prop where
  inThePart : ∀ read begin ending, ReadTurn read begin ending →
    (code read begin ending).1.start = read.offset - begin ∧
    (code read begin ending).1.count ≤ ending - read.offset
  inTheAnswer : ∀ read begin ending, ReadTurn read begin ending →
    (code read begin ending).1.count ≤ read.left
  step : ∀ read begin ending offset count k filled,
    ReadTurn read begin ending → k < count →
    ReadInvariant read offset count k filled →
    ReadInvariant (code read begin ending).2 offset count k
      (if count - read.left ≤ k ∧
          k - (count - read.left) < (code read begin ending).1.count
        then filled + 1 else filled)
  nextPart : ∀ read begin ending, ReadTurn read begin ending →
    (code read begin ending).2.left ≠ 0 →
    (code read begin ending).1.count = ending - read.offset

/-- What crux-llvm shows of `EndOfPart`. -/
structure EndFacts (endOfPart : (begin size : Nat) → Option Nat) : Prop where
  endOfAPart : ∀ begin size ending, begin < limit → size < limit →
    endOfPart begin size = some ending →
    begin ≤ ending ∧ ending - begin = size ∧ ending < limit
  refused : ∀ begin size, begin < limit → size < limit →
    endOfPart begin size = none → limit ≤ begin + size

/-- The loop of ReadAt, from the part `part` on, `turns` at most. `none` is a
read that failed, a part that is not there, or a turn too many. -/
def readParts (code : ReadCode) (parts : List Object) (ends : List Nat) :
    (turns part : Nat) → JoinedRead → Option (List UInt8)
  | 0, _, _ => none
  | turns + 1, part, read =>
    if read.left = 0 then some []
    else
      match parts[part]?, ends[part]? with
      | some object, some ending =>
        let begin := if part = 0 then 0 else ends.getD (part - 1) 0
        let (turn, next) := code read begin ending
        match object.read turn.start turn.count with
        | none => none
        | some bytes =>
          (readParts code parts ends turns (part + 1) next).map (bytes ++ ·)
      | _, _ => none

/-- The ends of the parts, or `none` if 64 bits cannot say them. -/
def endsOf (endOfPart : (begin size : Nat) → Option Nat) :
    (begin : Nat) → List Object → Option (List Nat)
  | _, [] => some []
  | begin, part :: rest =>
    match endOfPart begin part.size with
    | none => none
    | some ending => (endsOf endOfPart ending rest).map (ending :: ·)

/-- Join: the empty parts are left out. `none` is kOutOfRange. -/
def join (search : SearchCode) (code : ReadCode)
    (endOfPart : (begin size : Nat) → Option Nat) (all : List Object) :
    Option Object :=
  let parts := all.filter (fun part => part.size != 0)
  match endsOf endOfPart 0 parts with
  | none => none
  | some ends => some
    { size := ends.getLast?.getD 0
      read := fun offset count =>
        if offset + count ≤ ends.getLast?.getD 0 then
          match search.findPart ends offset with
          | none => none
          | some part =>
            readParts code parts ends (parts.length + 1) part
              { offset := offset, left := count }
        else none }

section Proof

/-- Where the part `i` begins in the whole. -/
private def startOf (contents : List (List UInt8)) (i : Nat) : Nat :=
  (contents.take i).flatten.length

private theorem startOf_succ (contents : List (List UInt8)) (i : Nat)
    (h : i < contents.length) :
    startOf contents (i + 1) = startOf contents i + contents[i].length := by
  unfold startOf
  rw [List.take_succ_eq_append_getElem h]
  simp only [List.flatten_append, List.length_append, List.flatten_cons,
    List.flatten_nil, List.append_nil]

private theorem startOf_mono (contents : List (List UInt8)) (i j : Nat)
    (h : i ≤ j) : startOf contents i ≤ startOf contents j := by
  obtain ⟨d, rfl⟩ := Nat.exists_eq_add_of_le h
  unfold startOf
  rw [List.take_add, List.flatten_append, List.length_append]
  omega

private theorem startOf_length (contents : List (List UInt8)) :
    startOf contents contents.length = contents.flatten.length := by
  unfold startOf
  rw [List.take_length]

/-- The whole, from where the part `i` begins. -/
private theorem drop_startOf (contents : List (List UInt8)) (i : Nat)
    (h : i < contents.length) :
    contents.flatten.drop (startOf contents i) =
      contents[i] ++ contents.flatten.drop (startOf contents (i + 1)) := by
  have split : ∀ j, contents.flatten.drop (startOf contents j) =
      (contents.drop j).flatten := by
    intro j
    have e : contents.flatten =
        (contents.take j).flatten ++ (contents.drop j).flatten := by
      rw [← List.flatten_append, List.take_append_drop]
    rw [e]
    exact List.drop_left' rfl
  rw [split, split, List.drop_eq_getElem_cons h, List.flatten_cons]

private theorem holder (contents : List (List UInt8)) (offset : Nat) :
    ∀ n, offset < startOf contents n →
      ∃ i, i < n ∧ startOf contents i ≤ offset ∧
        offset < startOf contents (i + 1) := by
  intro n
  induction n with
  | zero => intro h; simp [startOf] at h
  | succ n ih =>
    intro h
    by_cases before : offset < startOf contents n
    · obtain ⟨i, h1, h2⟩ := ih before
      exact ⟨i, by omega, h2⟩
    · exact ⟨n, by omega, by omega, h⟩

private theorem search_answers {code : SearchCode} (facts : code.Facts)
    (ends : List Nat) (offset answer : Nat) (fits : ends.length < limit)
    (ascend : ∀ i (h : i < ends.length), offset < ends[i] ↔ answer ≤ i) :
    ∀ turns range, range.last ≤ ends.length → range.first ≤ range.last →
      SearchInvariant range answer → range.last - range.first < turns →
      code.search ends offset turns range = some answer := by
  intro turns
  induction turns with
  | zero => intro _ _ _ _ h; omega
  | succ turns ih =>
    intro range inside order inv enough
    unfold SearchCode.search
    split
    · rename_i more
      have middle := facts.middle range (by omega) more
      have step := facts.step range answer (by omega) more inv
      have shorter := facts.shorter range answer (by omega) more inv
      have there : code.middle range < ends.length := by omega
      rw [List.getElem?_eq_getElem there]
      simp only
      have same : decide (offset < ends[code.middle range]) =
          decide (answer ≤ code.middle range) := by
        simp only [ascend _ there]
      rw [same]
      have := step.1
      unfold SearchInvariant at this
      exact ih _ (by omega) (by omega) step.1 (by omega)
    · unfold SearchInvariant at inv
      congr 1; omega

theorem findPart_answers {code : SearchCode} (facts : code.Facts)
    (ends : List Nat) (offset answer : Nat) (fits : ends.length < limit)
    (inside : answer ≤ ends.length)
    (ascend : ∀ i (h : i < ends.length), offset < ends[i] ↔ answer ≤ i) :
    code.findPart ends offset = some answer :=
  search_answers facts ends offset answer fits ascend _ _ (Nat.le_refl _)
    (Nat.zero_le _) ⟨Nat.zero_le _, inside⟩ (by simp)

/-- A turn moves the read by what it took. -/
private theorem turn_moves {code : ReadCode} (facts : code.Facts)
    {read : JoinedRead} {begin ending : Nat}
    (turn : ReadTurn read begin ending) :
    (code read begin ending).2.offset =
      read.offset + (code read begin ending).1.count ∧
    (code read begin ending).2.left + (code read begin ending).1.count =
      read.left := by
  have more := turn.more
  have taken := facts.inTheAnswer read begin ending turn
  have at_ := fun k (hk : k < read.left) =>
    facts.step read begin ending read.offset read.left k 0 turn hk
      ⟨Nat.le_refl _, by omega, by simp⟩
  obtain ⟨less, moved, _⟩ := at_ 0 (by omega)
  have count : (code read begin ending).1.count =
      read.left - (code read begin ending).2.left := by
    rcases Nat.lt_trichotomy (code read begin ending).1.count
      (read.left - (code read begin ending).2.left) with h | h | h
    · have := (at_ (code read begin ending).1.count (by omega)).2.2
      simp [h] at this
    · exact h
    · have := (at_ (read.left - (code read begin ending).2.left)
        (by omega)).2.2
      simp [h] at this
  omega

private structure Parts (parts : List Object) (ends : List Nat)
    (contents : List (List UInt8)) : Prop where
  partCount : parts.length = contents.length
  endCount : ends.length = contents.length
  has : ∀ i (h : i < parts.length) (h' : i < contents.length),
    parts[i].Has contents[i]
  ending : ∀ i (h : i < ends.length), ends[i] = startOf contents (i + 1)
  fits : contents.flatten.length < limit

private theorem begin_of {parts : List Object} {ends : List Nat}
    {contents : List (List UInt8)} (all : Parts parts ends contents) (i : Nat)
    (h : i < contents.length) :
    (if i = 0 then 0 else ends.getD (i - 1) 0) = startOf contents i := by
  have := all.endCount
  split
  · subst i; simp [startOf]
  · rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem (by omega)]
    simp only [Option.getD_some]
    rw [all.ending]
    congr 1; omega

private theorem slice_of_part {contents : List (List UInt8)} (i : Nat)
    (h : i < contents.length) (offset count : Nat)
    (begins : startOf contents i ≤ offset)
    (inside : offset + count ≤ startOf contents (i + 1)) :
    (contents[i].drop (offset - startOf contents i)).take count =
      (contents.flatten.drop offset).take count := by
  have e : contents.flatten.drop offset =
      (contents.flatten.drop (startOf contents i)).drop
        (offset - startOf contents i) := by
    rw [List.drop_drop]; congr 1; omega
  have := startOf_succ contents i h
  rw [e, drop_startOf contents i h, List.drop_append_of_le_length (by omega),
    List.take_append_of_le_length (by simp; omega)]

private theorem readParts_reads {code : ReadCode} (facts : code.Facts)
    {parts : List Object} {ends : List Nat} {contents : List (List UInt8)}
    (all : Parts parts ends contents) :
    ∀ turns part read, contents.length < turns + part →
      read.offset + read.left ≤ contents.flatten.length →
      (read.left ≠ 0 → startOf contents part ≤ read.offset ∧
        part < contents.length ∧
        read.offset ≤ startOf contents (part + 1)) →
      (∀ bytes, readParts code parts ends turns part read = some bytes →
        bytes = (contents.flatten.drop read.offset).take read.left) ∧
      ((∀ object ∈ parts, object.Sound) → part ≤ contents.length →
        (readParts code parts ends turns part read).isSome) := by
  have np := all.partCount
  have ne := all.endCount
  have fits := all.fits
  intro turns
  induction turns with
  | zero =>
    intro part read enough inside at_
    refine ⟨by simp [readParts], fun _ h => by omega⟩
  | succ turns ih =>
    intro part read enough inside at_
    unfold readParts
    split
    · rename_i none; simp [none]
    · rename_i more
      obtain ⟨begins, there, within⟩ := at_ more
      rw [List.getElem?_eq_getElem (by omega : part < parts.length),
        List.getElem?_eq_getElem (by omega : part < ends.length)]
      simp only
      rw [begin_of all part there, all.ending part (by omega)]
      have whole := startOf_mono contents (part + 1) contents.length (by omega)
      rw [startOf_length] at whole
      have turn : ReadTurn read (startOf contents part)
          (startOf contents (part + 1)) :=
        ⟨more, by omega, begins, within, by omega⟩
      have moves := turn_moves facts turn
      have part_ := facts.inThePart _ _ _ turn
      have next := facts.nextPart _ _ _ turn
      generalize code read (startOf contents part)
        (startOf contents (part + 1)) = result at *
      obtain ⟨⟨start, count⟩, after⟩ := result
      simp only at moves part_ next ⊢
      obtain ⟨rfl, small⟩ := part_
      have size := startOf_succ contents part there
      have has := all.has part (by omega) there
      have next_at : after.left ≠ 0 →
          startOf contents (part + 1) ≤ after.offset ∧
          part + 1 < contents.length ∧
          after.offset ≤ startOf contents (part + 1 + 1) := by
        intro h
        have := next h
        have last : part + 1 < contents.length := by
          rcases Nat.lt_or_ge (part + 1) contents.length with l | l
          · exact l
          · have e : part + 1 = contents.length := by omega
            have := startOf_length contents
            rw [← e] at this
            omega
        have := startOf_mono contents (part + 1) (part + 1 + 1) (by omega)
        omega
      have rest := ih (part + 1) after (by omega) (by omega) next_at
      constructor
      · intro bytes e
        split at e
        · simp at e
        · rename_i first read_first
          have first_is := has.read _ _ _ (by omega) read_first
          rw [slice_of_part part there _ _ begins (by omega)] at first_is
          simp only [Option.map_eq_some_iff] at e
          obtain ⟨others, read_others, rfl⟩ := e
          rw [rest.1 _ read_others, first_is, moves.1,
            show read.left = count + after.left by omega, List.take_add,
            List.drop_drop]
      · intro sound _
        have ok := sound parts[part] (List.getElem_mem _)
          (read.offset - startOf contents part) count
          (by rw [has.size]; omega)
        split
        · rename_i none; simp [none] at ok
        · simpa using rest.2 sound (by omega)

private theorem endsOf_ends {endOfPart : (begin size : Nat) → Option Nat}
    (facts : EndFacts endOfPart) : ∀ (pairs : List (Object × List UInt8)) begin
    ends, begin < limit → (∀ pair ∈ pairs, pair.1.Has pair.2) →
    endsOf endOfPart begin (pairs.map Prod.fst) = some ends →
    ends.length = pairs.length ∧
    begin + (pairs.map Prod.snd).flatten.length < limit ∧
    (∀ i (h : i < ends.length),
      ends[i] = begin + startOf (pairs.map Prod.snd) (i + 1)) := by
  intro pairs
  induction pairs with
  | nil =>
    intro begin ends fits _ e
    simp [endsOf] at e
    subst e
    simpa using fits
  | cons pair rest ih =>
    intro begin ends fits has e
    have first := has pair (by simp)
    simp only [List.map_cons, endsOf] at e
    split at e
    · simp at e
    · rename_i ending he
      have := facts.endOfAPart _ _ _ fits
        (by rw [first.size]; exact first.fits) he
      rw [first.size] at this
      simp only [Option.map_eq_some_iff] at e
      obtain ⟨others, ho, rfl⟩ := e
      obtain ⟨h1, h2, h3⟩ := ih ending others (by omega)
        (fun p h => has p (by simp [h])) ho
      refine ⟨by simp [h1], ?_, ?_⟩
      · simp only [List.map_cons, List.flatten_cons, List.length_append]
        omega
      intro i h
      cases i with
      | zero => simp [startOf]; omega
      | succ i =>
        simp only [List.getElem_cons_succ]
        rw [h3 i (by simpa using h)]
        simp [startOf]; omega

/-- **The whole has the bytes of its parts, in their order.** Each pair is a
part and its bytes. -/
theorem join_has {search : SearchCode} {code : ReadCode}
    {endOfPart : (begin size : Nat) → Option Nat} (searchFacts : search.Facts)
    (facts : code.Facts) (endFacts : EndFacts endOfPart)
    (all : List (Object × List UInt8)) (few : all.length < limit)
    (has : ∀ pair ∈ all, pair.1.Has pair.2) {whole : Object}
    (e : join search code endOfPart (all.map Prod.fst) = some whole) :
    whole.Has (all.map Prod.snd).flatten ∧
    ((∀ pair ∈ all, pair.1.Sound) → whole.Sound) := by
  let pairs := all.filter (fun pair => pair.1.size != 0)
  have kept : (all.map Prod.fst).filter (fun part => part.size != 0) =
      pairs.map Prod.fst := by
    simp only [pairs, List.filter_map]; rfl
  have same : (all.map Prod.snd).flatten = (pairs.map Prod.snd).flatten := by
    simp only [pairs]
    clear e kept pairs few
    induction all with
    | nil => rfl
    | cons pair rest ih =>
      have ih := ih (fun p h => has p (by simp [h]))
      have size := (has pair (by simp)).size
      rw [List.filter_cons]
      split
      · simp [ih]
      · rename_i empty
        have : pair.2 = [] := by
          apply List.eq_nil_of_length_eq_zero
          simp at empty; omega
        simp [ih, this]
  have pairs_has : ∀ pair ∈ pairs, pair.1.Has pair.2 :=
    fun p h => has p ((List.mem_filter.mp h).1)
  have pairs_few : pairs.length < limit :=
    Nat.lt_of_le_of_lt (List.length_filter_le _ _) few
  unfold join at e
  simp only [kept] at e
  split at e
  · simp at e
  · rename_i ends he
    simp only [Option.some.injEq] at e
    obtain ⟨h1, h2, h3⟩ := endsOf_ends endFacts pairs 0 ends (by decide)
      pairs_has he
    have parts : Parts (pairs.map Prod.fst) ends (pairs.map Prod.snd) := by
      refine ⟨by simp, by simp [h1], ?_, fun i h => by simpa using h3 i h,
        by omega⟩
      intro i h h'
      simp only [List.getElem_map]
      exact pairs_has _ (List.getElem_mem _)
    have last : ends.getLast?.getD 0 =
        (pairs.map Prod.snd).flatten.length := by
      rw [List.getLast?_eq_getElem?]
      by_cases none : pairs.length = 0
      · have : pairs = [] := List.eq_nil_of_length_eq_zero none
        have : ends = [] := List.eq_nil_of_length_eq_zero (by omega)
        simp [*]
      · rw [List.getElem?_eq_getElem (by omega)]
        simp only [Option.getD_some]
        rw [parts.ending, ← startOf_length]
        congr 1; simp; omega
    rw [last] at e
    subst e
    rw [same]
    have reads : ∀ offset count, offset + count ≤
        (pairs.map Prod.snd).flatten.length → ∃ part, part ≤ pairs.length ∧
        search.findPart ends offset = some part ∧
        (count ≠ 0 → startOf (pairs.map Prod.snd) part ≤ offset ∧
          part < (pairs.map Prod.snd).length ∧
          offset ≤ startOf (pairs.map Prod.snd) (part + 1)) := by
      intro offset count inside
      rcases Nat.lt_or_ge offset (pairs.map Prod.snd).flatten.length
        with less | end_
      · rw [← startOf_length] at less
        obtain ⟨i, there, begins, within⟩ := holder _ _ _ less
        have there' : i < pairs.length := by simpa using there
        refine ⟨i, by omega, ?_, fun _ => ⟨begins, there, by omega⟩⟩
        apply findPart_answers searchFacts _ _ _ (by omega) (by omega)
        intro j hj
        rw [parts.ending j hj]
        constructor
        · intro h
          rcases Nat.lt_or_ge j i with l | l
          · have := startOf_mono (pairs.map Prod.snd) (j + 1) i (by omega)
            omega
          · exact l
        · intro h
          have := startOf_mono (pairs.map Prod.snd) (i + 1) (j + 1) (by omega)
          omega
      · refine ⟨pairs.length, Nat.le_refl _, ?_, fun h => by omega⟩
        apply findPart_answers searchFacts _ _ _ (by omega) (by omega)
        intro j hj
        rw [parts.ending j hj]
        have := startOf_mono (pairs.map Prod.snd) (j + 1)
          (pairs.map Prod.snd).length (by simp; omega)
        rw [startOf_length] at this
        omega
    refine ⟨⟨rfl, by omega, ?_⟩, ?_⟩
    · intro offset count bytes inside e
      obtain ⟨part, there, found, at_⟩ := reads offset count inside
      simp only [inside, ite_true, found] at e
      exact (readParts_reads facts parts _ part
        { offset := offset, left := count } (by simp; omega) inside at_).1 _ e
    · intro sound offset count inside
      simp only at inside ⊢
      obtain ⟨part, there, found, at_⟩ := reads offset count inside
      simp only [inside, ite_true, found]
      refine (readParts_reads facts parts _ part
        { offset := offset, left := count } (by simp; omega) inside at_).2
        ?_ (by simpa using there)
      intro object h
      simp only [List.mem_map] at h
      obtain ⟨pair, h, rfl⟩ := h
      exact sound pair ((List.mem_filter.mp h).1)

end Proof

/-- Middle and Narrow of join.cc. -/
def searchCode : SearchCode where
  middle range := range.first + (range.last - range.first) / 2
  narrow range beyond :=
    let middle := range.first + (range.last - range.first) / 2
    if beyond then { first := range.first, last := middle }
    else { first := middle + 1, last := range.last }

/-- JoinedRead::Step of join.cc. -/
def readStep : ReadCode := fun read begin ending =>
  let count := min read.left (ending - read.offset)
  ({ start := read.offset - begin, count := count },
    { offset := read.offset + count, left := read.left - count })

/-- EndOfPart of join.cc. -/
def endOfPart (begin size : Nat) : Option Nat :=
  if limit - 1 - begin < size then none else some (begin + size)

/-! The facts do not contradict each other: the code as written has them. -/

theorem searchCode_facts : searchCode.Facts := by
  constructor
  · intro range _ _; simp only [searchCode]; omega
  · intro range answer _ _ inv
    simp only [searchCode, SearchInvariant] at *
    split
    · rename_i h; have := of_decide_eq_true h; dsimp only; omega
    · rename_i h; have : ¬_ := fun yes => h (decide_eq_true yes)
      dsimp only; omega
  · intro range answer _ _ inv
    simp only [searchCode, SearchInvariant] at *
    split
    · rename_i h; have := of_decide_eq_true h; dsimp only; omega
    · rename_i h; have : ¬_ := fun yes => h (decide_eq_true yes)
      dsimp only; omega

private theorem filled_once {left count k taken : Nat} (inside : left ≤ count)
    (some_ : taken ≤ left) :
    (if count - left ≤ k ∧ k - (count - left) < taken
      then (if k < count - left then 1 else 0) + 1
      else if k < count - left then 1 else 0) =
    if k < count - (left - taken) then 1 else 0 := by
  split <;> (try split) <;> (try split) <;> omega

theorem readStep_facts : readStep.Facts := by
  constructor
  · intro read begin ending _; exact ⟨rfl, Nat.min_le_right _ _⟩
  · intro read begin ending _; simp only [readStep]; omega
  · intro read begin ending offset count k filled _ _ inv
    simp only [readStep, ReadInvariant] at *
    obtain ⟨_, _, rfl⟩ := inv
    exact ⟨by omega, by omega, filled_once (by omega) (by omega)⟩
  · intro read begin ending _; simp only [readStep]; omega

theorem endOfPart_facts : EndFacts endOfPart := by
  constructor
  · intro begin size ending _ _ e
    unfold endOfPart at e
    split at e <;> simp at e
    omega
  · intro begin size _ _ e
    unfold endOfPart at e
    split at e <;> simp at e
    omega

end Refold
