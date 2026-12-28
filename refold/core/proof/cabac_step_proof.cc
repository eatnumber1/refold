// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// H.264's arithmetic coder read and written again (refold/h264_cabac.h).
//
// Claim: whatever bits CabacReader reads, CabacWriter writes them again, if it
// gets the same kinds of steps and the decisions that were read, and if the
// last bit is a stop bit.
//
// By induction over the steps and over the bytes that go out. The stream is a
// number, and so is what is written. Between two steps, over the same bits:
//
// - The two ranges and the two contexts are the same, and what is written plus
//   the reader's offset is what was read (Invariant). The offset is less than
//   the range.
// - A carry may be missing from the bytes that are not out yet. With it, they
//   are the stream's: `pending` plus the carry, and each of the run 0xFF plus
//   the carry.
//
// Proved: a step of any kind from any such state leads to such a state, if the
// reader has 8 bits ahead. If it has more, it does the same
// (cabac_ahead_proof.cc). Each byte that is taken out leads to such a state
// too, and is the stream's (cabac_byte_proof.cc). At the end, what is written
// is what was read, and no carry is missing.
//
// By hand: that the start is such a state, where the offset is the first 9
// bits; that CabacReader and CabacWriter call the steps as these need it, and
// Fill gives the bits of the stream in their order; and that both sides of a
// decision compute the same from the context, which they have in common.
//
// Taken for granted: the offset is less than the range at the start. The
// standard has no other stream, CabacReader::ends_right() says no of one, and
// h264_cabac_test.cc reads some.
#include <cstdint>

#include "refold/core/proof/cabac_invariant.h"
#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

namespace refold {
namespace {

// The writer and a reader that has no more ahead than it needs. What the step
// does to the numbers does not depend on how many bits the writer has.
void ProveStep() {
  CabacReaderState reader = AnyReader(kCabacStepBits);
  CabacWriterState writer;
  writer.low = AnyNumber();
  Assume(writer.low < uint64_t{1} << (kCabacMostBits + 1));
  writer.range = reader.range;
  writer.bits = AnyUpTo(kCabacMostBits);
  uint32_t bits = writer.bits;
  uint64_t end = writer.low + writer.range;
  // What was read, with the bits that are ahead.
  uint64_t all = (writer.low << reader.ahead) + reader.value;

  Kind kind = EachKind();
  uint32_t less_likely = AnyPart(reader.range);
  bool bit = Read(kind, reader, less_likely);
  if (kind == kDecision) {
    WriteCabacPart(writer, less_likely, bit);
  } else if (kind == kBypass) {
    WriteCabacBypass(writer, bit);
  } else {
    WriteCabacTerminate(writer, bit);
  }
  Check(reader.range == writer.range, "ranges");
  Check(reader.ahead <= kCabacStepBits, "ahead");
  uint32_t read = kCabacStepBits - reader.ahead;
  Check(writer.bits == bits + read, "bits");
  if (kind == kTerminate && bit) {
    // The end of the codeword, if its last bit is the stop bit.
    Assume((all >> reader.ahead & 1) != 0);
    Check(writer.low == all >> reader.ahead && writer.low < end, "ends");
  } else {
    Check(reader.range >= 256 && reader.range <= 510, "range");
    Check(reader.value < uint64_t{reader.range} << reader.ahead, "offset");
    Check((writer.low << reader.ahead) + reader.value == all, "sum");
    Check(writer.low + writer.range <= end << read, "within");
  }
  Reached();
}

// That is enough for the invariant to hold after a step. One that reads n bits
// is, for this, n steps that read one each, where the slack and `low` are
// doubled, and then one that reads none.
void ProveInvariant() {
  constexpr uint64_t kMostSlack = 510 << kCabacStepBits;
  CabacWriterState writer = AnyWriter(9, kCabacMostBits + kCabacStepBits);
  uint64_t offset = AnyNumber();
  uint64_t slack = AnyNumber();
  Assume(slack <= kMostSlack);
  Stream stream = AnyStream();
  Assume(Invariant(writer, offset, slack, stream));

  if (AnyBool()) {
    uint64_t next = AnyBool() ? 1 : 0;
    writer.low *= 2;
    ++writer.bits;
    stream.bits = stream.bits * 2 + next;
    Check(Invariant(writer, offset * 2 + next, slack * 2, stream), "a bit");
    ReachedPart("reached_bit");
    return;
  }
  uint64_t sum = writer.low + offset;
  uint64_t end = writer.low + slack;
  writer.low = AnyNumber();
  Assume(writer.low <= sum);
  slack = AnyNumber();
  Assume(slack <= kMostSlack && writer.low + slack <= end);
  offset = sum - writer.low;
  Assume(offset < slack);
  Check(Invariant(writer, offset, slack, stream), "narrower");
  ReachedPart("reached_narrower");
}

}  // namespace
}  // namespace refold

int main() {
  if (refold::AnyBool()) {
    refold::ProveStep();
  } else {
    refold::ProveInvariant();
  }
  return 0;
}
