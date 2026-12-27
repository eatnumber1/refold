// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The ranges of reads and slices (InRange, refold/core/bytes.h).
//
// Proved, for all numbers: a range is accepted exactly if its end does not pass
// the size, with no sum that overflows; and a range of a slice, moved by where
// the slice begins, is in the whole. There is no loop, so no invariant.
#include <cstdint>

#include "refold/core/bytes.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

void Prove() {
  uint64_t whole = AnyNumber();
  uint64_t begin = AnyNumber();
  uint64_t size = AnyNumber();
  bool accepted = InRange(whole, begin, size);
  uint64_t end = begin + size;
  Check(accepted == (end >= begin && end <= whole), "range");
  if (!accepted) return;

  uint64_t offset = AnyNumber();
  uint64_t count = AnyNumber();
  if (!InRange(size, offset, count)) return;
  Check(begin + offset >= begin, "slice");
  Check(InRange(whole, begin + offset, count), "slice");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
