// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The list of pieces of a container (Coverage, refold/core/pieces.h).
//
// Claim: whatever pieces are proposed, however many, those that are taken cover
// a container of any size with no gap and no overlap, once the rest is taken as
// the last.
//
// The claim is of one byte of the container, at the position `k`, which is any,
// and `holders` counts the pieces that have it. Proved: the invariant holds at
// the start; a step with a piece of any size keeps it; and once all is covered,
// exactly one piece has the byte. The rest is always taken, unless it is empty.
//
// In lean/Refold/Pieces.lean: CheckPieces takes each piece with one step,
// compares or keeps the bytes from where `covered` was before it, and adds up
// the sizes of raw neighbours that it makes one piece.
#include <cstdint>

#include "refold/core/pieces.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

bool Invariant(const Coverage &coverage, uint64_t k, uint64_t holders) {
  return coverage.covered <= coverage.size &&
         holders == (k < coverage.covered ? 1 : 0);
}

void Prove() {
  uint64_t size = AnyNumber();
  uint64_t k = AnyNumber();
  Check(Invariant({.size = size, .covered = 0}, k, 0), "base");

  Coverage coverage = {.size = size, .covered = AnyNumber()};
  uint64_t holders = AnyNumber();
  Assume(Invariant(coverage, k, holders));
  if (coverage.covered == size) {
    Check(holders == (k < size ? 1 : 0), "end");
  }

  uint64_t piece = AnyNumber();
  uint64_t begin = coverage.covered;
  bool taken = coverage.Step(piece);
  if (taken) {
    Check(piece != 0, "empty");
    if (IsIn(k, begin, piece)) ++holders;
  } else {
    Check(coverage.covered == begin, "refused");
    Check(piece == 0 || piece > size - begin, "fits");
  }
  Check(coverage.size == size, "size");
  Check(Invariant(coverage, k, holders), "step");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
