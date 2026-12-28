-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
import Refold.Cost
import Refold.Gate
import Refold.Pieces
import Refold.Join
import Refold.Reach
import Refold.Store
import Refold.Sweep
import Refold.HashTree
/-!
What the theorems rest on. This file does not compile if

- a theorem uses an axiom that is not Lean's own, as one with a `sorry` does;
- a file of C++ that a `Facts` or a model was written from has changed, other
  than in lines that are only a comment.

The last is a reminder, not a proof: compare the change with what is named beside
the file, mend that, and then put in the hash that the error shows.
-/
namespace Refold

/-! ### Axioms -/

/-- info: 'Refold.compare_same' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms compare_same
/-- info: 'Refold.compare_passes' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms compare_passes
/-- info: 'Refold.compare_ends' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms compare_ends
/-- info: 'Refold.checkPieces_together' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms checkPieces_together
/-- info: 'Refold.join_has' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms join_has
/-- info: 'Refold.reaches_not' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms reaches_not
/-- info: 'Refold.commit_makes' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms commit_makes
/-- info: 'Refold.nothing_is_lost' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms nothing_is_lost
/-- info: 'Refold.no_root_is_lost' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms no_root_is_lost
/-- info: 'Refold.gets_once' depends on axioms: [propext] -/
#guard_msgs in #print axioms gets_once

/-- info: 'Refold.check_proves' depends on axioms: [propext] -/
#guard_msgs in #print axioms check_proves
/-- info: 'Refold.check_passes' depends on axioms: [propext, Classical.choice] -/
#guard_msgs in #print axioms check_passes

/-- info: 'Refold.cost_is_constant' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms cost_is_constant
/-- info: 'Refold.calculated_is_enough' depends on axioms: [propext, Classical.choice, Quot.sound] -/
#guard_msgs in #print axioms calculated_is_enough
/-- info: 'Refold.cost_is_whole' depends on axioms: [propext, Quot.sound] -/
#guard_msgs in #print axioms cost_is_whole

/-! A planted hole is seen, by the compiler and in the axioms. -/

/-- error: declaration uses `sorry` -/
#guard_msgs in theorem planted : False := sorry
/-- info: 'Refold.planted' depends on axioms: [sorryAx] -/
#guard_msgs in #print axioms planted

/-! ### The code -/

/-- Stands for the code of a file, without the lines that are only a comment. -/
def mark (file : String) : UInt64 :=
  let isCode (line : String) := !line.trimAsciiStart.copy.startsWith "//"
  ("\n".intercalate ((file.splitOn "\n").filter isCode)).hash

/-! What all premises rest on: the numbers and bytes that a harness calls any. -/
/-- info: 11421760915211892953 -/
#guard_msgs in #eval mark (include_str "../../harness.h")
/-! `GateInvariant` and `GateCode.Facts` -/
/-- info: 16818385068860419816 -/
#guard_msgs in #eval mark (include_str "../../gate_proof.cc")
/-! `CoverageInvariant` and `CoverageCode.Facts` -/
/-- info: 17597147680307761791 -/
#guard_msgs in #eval mark (include_str "../../coverage_proof.cc")
/-! `ReadInvariant`, `ReadCode.Facts` and `EndFacts` -/
/-- info: 10796639449005194553 -/
#guard_msgs in #eval mark (include_str "../../join_proof.cc")
/-! `SearchInvariant` and `SearchCode.Facts` -/
/-- info: 10761707180730643656 -/
#guard_msgs in #eval mark (include_str "../../find_part_proof.cc")
/-! `slice` -/
/-- info: 14614637488531588187 -/
#guard_msgs in #eval mark (include_str "../../../bytes.cc")
/-! `GateCode.compare` -/
/-- info: 7436316613714818397 -/
#guard_msgs in #eval mark (include_str "../../../gate.cc")
/-! `appendRaw`, `keeps` and `checkPieces` -/
/-- info: 13290543428464469030 -/
#guard_msgs in #eval mark (include_str "../../../pieces.cc")
/-! `readParts`, `SearchCode.findPart` and `join` -/
/-- info: 3989600327643190266 -/
#guard_msgs in #eval mark (include_str "../../../join.cc")
/-! `ComeUponCode.Facts` -/
/-- info: 1987818503513064454 -/
#guard_msgs in #eval mark (include_str "../../reach_proof.cc")
/-! `comeUpon` -/
/-- info: 10099155407969057148 -/
#guard_msgs in #eval mark (include_str "../../../reach_step.h")
/-! `ComeUponCode.reaches` -/
/-- info: 13142800221351714228 -/
#guard_msgs in #eval mark (include_str "../../../reach.cc")
/-! `Gets`, `Makes` and `Step` -/
/-- info: 1003037723293226143 -/
#guard_msgs in #eval mark (include_str "../../../../store.cc")
/-! `cost`, `Takes` and `Ends` -/
/-- info: 17877801307721613620 -/
#guard_msgs in #eval mark (include_str "../../../../read_time.cc")
/-! `descend`, `check` and `PartTree.kept` -/
/-- info: 13213843124988338747 -/
#guard_msgs in #eval mark (include_str "../../../hash_tree.cc")

end Refold
