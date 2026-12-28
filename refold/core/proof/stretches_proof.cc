// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stretches of a file that follow one another (refold/stretches.h).
//
// Claim: of any numbers, those stretches that are taken ascend, do not overlap,
// and each has a byte in the part that was asked for. So there are at most as
// many as that part has bytes.
//
// By induction over the stretches. The invariant is that place() is where the
// last one ends. Proved, for the first and for one behind any other.
#include <algorithm>
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/stretches.h"

namespace refold {
namespace {

void Prove() {
  uint64_t begin = AnyNumber();
  uint64_t end = AnyNumber();
  Stretches stretches(begin, end);
  Check(stretches.place() == begin, "base");

  // Any one before it, or none.
  bool has_one = stretches.Add(AnyNumber(), AnyNumber());
  uint64_t before = stretches.place();

  uint64_t next = AnyNumber();
  uint64_t size = AnyNumber();
  if (!stretches.Add(next, size)) {
    Check(stretches.place() == before, "not-taken");
    return;
  }
  Check(!has_one || next >= before, "overlap");
  Check(stretches.place() > next, "step");
  Check(stretches.place() - next == size, "step");
  // A byte of both is at the greater of the two beginnings.
  uint64_t first = std::max(begin, next);
  Check(first < end, "inside");
  Check(first < stretches.place(), "inside");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
