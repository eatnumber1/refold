// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The search for the part that holds an offset (refold/core/join.h).
//
// Claim: for ends that ascend, in a list of any length, FindPart answers the
// number of parts that end at or before the offset.
//
// `answer` stands for that number. The ends ascend, so the part `i` ends beyond
// the offset exactly if i >= answer. Proved: the invariant holds for the whole
// list; a turn looks inside the range, keeps the invariant and makes the range
// shorter; and an empty range is at the answer.
#include <cstddef>

#include "refold/core/join.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

bool Invariant(PartRange range, size_t answer) {
  return range.first <= answer && answer <= range.last;
}

void Prove() {
  size_t parts = AnyNumber();
  size_t answer = AnyNumber();
  Assume(answer <= parts);
  Check(Invariant({.first = 0, .last = parts}, answer), "base");

  PartRange range = {.first = AnyNumber(), .last = AnyNumber()};
  Assume(range.last <= parts);
  Assume(Invariant(range, answer));
  if (range.first == range.last) {
    Check(range.first == answer, "end");
    return;
  }

  size_t middle = Middle(range);
  PartRange next = Narrow(range, middle >= answer);

  Check(range.first <= middle && middle < range.last, "middle");
  Check(Invariant(next, answer), "step");
  Check(next.last <= parts, "step");
  Check(next.last - next.first < range.last - range.first, "shorter");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
