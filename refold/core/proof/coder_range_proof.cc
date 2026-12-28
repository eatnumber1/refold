// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic coder's range (refold/coder_range.h).
//
// Claim: whoever reads the bytes that were written gets the same bits, however
// many there are and whatever chances they were given.
//
// Read from any place on, the bytes with zeros behind them are a number, of
// which the reader looks at the first 4 bytes. The invariant is that these are
// in the range that the writer had there. By induction from the end to the
// beginning, for the writer knows its range before the bytes that follow.
// Proved: the last byte is in the range at the end. If the number is in the
// range after a byte was taken out, or after a bit, it was in the one before.
// And then the reader, which knows that range, tells the same bit.
//
// Also proved, for bytes that nobody wrote: a range has two numbers before each
// bit, so that both bits have a part of it, and a byte is taken out at most 4
// times in a row.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/coder_range.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

uint32_t AnyNumber32() { return static_cast<uint32_t>(AnyNumber()); }

bool Invariant(const CoderRange &range, uint32_t number) {
  return IsIn(number, range.low, uint64_t{range.high} - range.low + 1);
}

CoderRange AnyRange() {
  CoderRange range = {.low = AnyNumber32(), .high = AnyNumber32()};
  Assume(range.low <= range.high);
  return range;
}

void ProveBit() {
  CoderRange range = AnyRange();
  Assume(!range.HasByte());
  Check(range.low < range.high, "two-numbers");
  uint32_t split = range.Split(AnyNumber32());
  Check(IsIn(split, range.low, uint64_t{range.high} - range.low), "split");

  bool bit = AnyBool();
  CoderRange next = range;
  next.Take(bit, split);
  Check(next.low <= next.high, "not-empty");
  uint32_t number = AnyNumber32();
  Assume(Invariant(next, number));
  Check(Invariant(range, number), "bit-before");
  Check((number <= split) == bit, "bit");
}

void ProveByte() {
  CoderRange range = AnyRange();
  Assume(range.HasByte());
  uint32_t byte = range.high >> 24;
  CoderRange next = range;
  next.Shift();
  Check(next.low <= next.high, "byte-not-empty");
  // So after 4 of them the range is whole.
  Check(next.high - next.low >= 0xFF, "wider");
  uint32_t number = AnyNumber32();
  Assume(Invariant(next, number));
  Check(Invariant(range, byte << 24 | number >> 8), "byte-before");
}

void ProveEnd() {
  CoderRange range = AnyRange();
  Assume(!range.HasByte());
  Check(Invariant(range, uint32_t{range.LastByte()} << 24), "end");
  // Or, if bytes follow that are not zeros, the four of the lowest number.
  Check(Invariant(range, range.low), "end-before-others");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveBit();
  refold::ProveByte();
  refold::ProveEnd();
  return 0;
}
