// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes of plain bits (PlainBits in refold/fast_step.h).
//
// Claim: whoever takes bits out of the bytes, as many at a time as were put in,
// gets the values that were put in. By induction over the values: the writer
// holds the first bits of the next byte, less than 8, and the reader the others
// of that byte if there are any. From any such state, whatever the next value
// is, the reader gets it out of the bytes that the writer makes of it, and the
// invariant holds again. The bytes that follow are 3 that may be anything.
#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/fast_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// `count` bits that are the lowest of `bits`, behind others that were taken out
// already.
PlainBits Holding(uint32_t bits, uint32_t count) {
  PlainBits plain;
  plain.Put(static_cast<uint32_t>(AnyNumber()), 8);
  plain.Put(static_cast<uint32_t>(AnyNumber()) & 0xFF, 8);
  plain.TakeByte();
  plain.TakeByte();
  if (count > 0) plain.Put(bits & ((1U << count) - 1), count);
  return plain;
}

// `held` bits of the next byte, `byte`, are written. Whether the two agree on
// that.
bool Invariant(PlainBits writer, PlainBits reader, uint32_t held,
               uint8_t byte) {
  if (writer.count() != held || held >= 8) return false;
  if (held == 0) return reader.count() == 0;
  return reader.count() == 8 - held &&
         writer.Take(held) == uint32_t{byte} >> (8 - held) &&
         reader.Take(8 - held) == (byte & ((1U << (8 - held)) - 1));
}

void ProveValue() {
  std::array<uint8_t, 3> bytes = {AnyByte(), AnyByte(), AnyByte()};
  auto held = static_cast<uint32_t>(AnyNumber());
  Assume(held < 8);
  PlainBits writer = Holding(uint32_t{bytes[0]} >> (8 - held), held);
  PlainBits reader = Holding(bytes[0], held == 0 ? 0 : 8 - held);
  Check(Invariant(writer, reader, held, bytes[0]), "start");

  auto count = static_cast<uint32_t>(AnyNumber());
  Assume(count <= PlainBits::kMost);
  uint32_t value = static_cast<uint32_t>(AnyNumber()) & ((1U << count) - 1);
  writer.Put(value, count);
  size_t written = 0;
  while (writer.HasByte()) {
    Check(written < 2, "written");
    // The bytes are those that the writer makes.
    Assume(writer.TakeByte() == bytes[written]);
    ++written;
  }
  uint32_t left = (held + count) % 8;
  Check(writer.count() == left && written == (held + count) / 8, "written");
  if (left > 0) {
    PlainBits rest = writer;
    Assume(rest.Take(left) == uint32_t{bytes[written]} >> (8 - left));
  }

  size_t read = held == 0 ? 0 : 1;
  while (!reader.Has(count)) {
    Check(read < 3, "read");
    reader.PutByte(bytes[read++]);
  }
  Check(reader.Take(count) == value, "value");
  Check(Invariant(writer, reader, left, bytes[written < 3 ? written : 2]),
        "step");
  if (written == 2) ReachedPart("two_bytes");
  if (written == 0) ReachedPart("no_byte");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveValue();
  return 0;
}
