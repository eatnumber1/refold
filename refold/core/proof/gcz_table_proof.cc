// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The table of blocks in a GCZ (refold/gcz_table.h).
//
// Claim: every table of pointers that the split accepts comes back from what
// the record has of its blocks, however many they are.
//
// By induction over the blocks. The invariant is that writer and reader agree
// on where the block begins, which is 0 at the start. Proved, for any two
// pointers one after another: if the block is accepted, the record gives it
// back, whether zlib makes it or it is kept in the rest; the pointer that is
// made is the one that was read; and the next block begins where the next
// pointer says.
//
// Taken for granted: the loops in gcz.cc read the pointers, write the record
// and make the pointers in one order, which its tests show.
#include <cstdint>
#include <optional>

#include "refold/core/proof/harness.h"
#include "refold/gcz_table.h"

namespace refold {
namespace {

void Prove() {
  uint64_t begin = AnyNumber();
  uint64_t pointer = AnyNumber();
  uint64_t next = AnyNumber();
  std::optional<GczBlock> read = ReadGczBlock(pointer, next, begin);
  if (!read.has_value()) return;
  if (AnyBool()) read->kind = InRest(read->kind);

  std::optional<GczBlock> back = DecodeGczBlock(CodeGczBlock(*read));
  Check(back.has_value(), "decodes");
  if (!back.has_value()) return;
  Check(back->size == read->size && back->kind == read->kind, "same");
  Check(MakeGczPointer(begin, back->kind) == pointer, "pointer");
  Check(begin + back->size == (next & ~kGczStoredBit), "step");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
