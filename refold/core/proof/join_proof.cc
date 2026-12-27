// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reading objects put one after another (JoinedRead and EndOfPart,
// refold/core/join.h).
//
// Claim: a read of any range of the whole fills each byte of the answer once,
// with the right byte of the right part, for parts of any number and size.
//
// The claim is of one byte of the answer, at the position `k`, which is any,
// and `filled` counts how often it was filled. Proved: the invariant holds at
// the start, given that FindPart found the part that holds the first byte
// (find_part_proof.cc); a step in a part of any size reads only inside the part
// and keeps it, and if anything is left, the next part begins where the read
// goes on; and with nothing left, the byte was filled once. The ends are those
// of parts put one after another, or are refused.
//
// In lean/Refold/Join.lean: the loop of the read takes one step for each part,
// in their order, and hands the part the next `count` bytes of the answer to
// fill.
#include <cstdint>
#include <optional>

#include "refold/core/join.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

// A read of `count` bytes of the whole from `offset`.
struct Asked {
  uint64_t offset = 0;
  uint64_t count = 0;
};

bool Invariant(const JoinedRead &read, const Asked &asked, uint64_t k,
               uint64_t filled) {
  uint64_t done = asked.count - read.left;
  return read.left <= asked.count && read.offset == asked.offset + done &&
         filled == (k < done ? 1 : 0);
}

// Any number that added to `sum` still fits in 64 bits.
uint64_t AnyMore(uint64_t sum) {
  uint64_t more = AnyNumber();
  Assume(more <= ~sum);
  return more;
}

void ProveRead() {
  // Every state that the invariant allows: the whole is what lies before the
  // read, what is done, what is left, and what lies after the read.
  uint64_t before_read = AnyNumber();
  uint64_t done = AnyMore(before_read);
  uint64_t left = AnyMore(before_read + done);
  uint64_t after_read = AnyMore(before_read + done + left);
  Asked asked = {.offset = before_read, .count = done + left};
  uint64_t k = AnyNumber();
  Assume(k < asked.count);
  Check(Invariant({.offset = asked.offset, .left = asked.count}, asked, k, 0),
        "base");
  JoinedRead read = {.offset = before_read + done, .left = left};
  uint64_t filled = k < done ? 1 : 0;
  Check(Invariant(read, asked, k, filled), "state");
  if (left == 0) {
    Check(filled == 1, "end");
    return;
  }

  // The part: where it begins is so far before the read's offset, and where it
  // ends so far after it, in the whole.
  uint64_t before = AnyNumber();
  uint64_t after = AnyNumber();
  Assume(before <= before_read + done);
  Assume(after <= left + after_read);
  auto [from, count] =
      read.Step(before_read + done - before, before_read + done + after);

  Check(from == before && count <= after, "in-the-part");
  Check(count <= left, "in-the-answer");
  // The byte `from + i` of the part goes to `done + i`, for each i < count, and
  // `from` is the byte `before_read + done` of the whole: what the answer has
  // at `done`.
  if (IsIn(k, done, count)) ++filled;
  Check(Invariant(read, asked, k, filled), "step");
  if (read.left != 0) {
    Check(count == after, "next-part");
    Check(after < left + after_read, "there-is-a-next-part");
  }
  Reached();
}

void ProveEnds() {
  uint64_t begin = AnyNumber();
  uint64_t size = AnyNumber();
  std::optional<uint64_t> end = EndOfPart(begin, size);
  if (end.has_value()) {
    Check(*end >= begin && *end - begin == size, "end-of-a-part");
  } else {
    Check(begin + size < begin, "refused");
  }
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveEnds();
  refold::ProveRead();
  return 0;
}
