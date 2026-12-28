// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What holds between two steps of H.264's arithmetic coder, read and written
// again: for cabac_step_proof.cc, which says what is proved, and
// cabac_byte_proof.cc.
#ifndef REFOLD_CORE_PROOF_CABAC_INVARIANT_H_
#define REFOLD_CORE_PROOF_CABAC_INVARIANT_H_

#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/h264_cabac_step.h"
#endif
#include PROVED_HEADER

namespace refold {

inline uint64_t Ones(uint32_t bits) { return (uint64_t{1} << bits) - 1; }

inline uint32_t AnyUpTo(uint32_t most) {
  uint64_t number = AnyNumber();
  Assume(number <= most);
  return static_cast<uint32_t>(number);
}

// The stream's bits in place of the writer's `low`, and its bytes in place of
// `pending` and of each of the run.
struct Stream {
  uint64_t bits = 0;
  uint8_t pending = 0;
  uint8_t run = 0;
};

// `slack` is the range, or 1 once the codeword has ended: `low` grows by less.
inline bool Invariant(const CabacWriterState &writer, uint64_t offset,
                      uint64_t slack, const Stream &stream) {
  uint64_t sum = writer.low + offset;
  uint64_t carry = sum > Ones(writer.bits) ? 1 : 0;
  uint64_t most = Ones(writer.bits) + 1;
  // Only a carry into a byte that has room for it can come.
  uint64_t may_carry =
      (writer.has_pending ? 1U : 0U) & (writer.pending != 0xFF ? 1U : 0U);
  uint64_t end = most + (most >> 7) * may_carry;
  // No branch, which would double the paths of the proof.
  bool holds = offset < slack;
  holds &= writer.low + slack <= end;
  holds &= stream.bits == (sum & Ones(writer.bits));
  holds &= stream.run == static_cast<uint8_t>(0xFF + carry);
  bool pending = stream.pending == static_cast<uint8_t>(writer.pending + carry);
  holds &= writer.has_pending ? pending : writer.run == 0;
  return holds;
}

inline CabacWriterState AnyWriter(uint32_t least_bits, uint32_t most_bits) {
  CabacWriterState writer;
  writer.low = AnyNumber();
  writer.range = AnyUpTo(510);
  writer.bits = AnyUpTo(most_bits);
  writer.has_pending = AnyBool();
  writer.pending = AnyByte();
  writer.run = AnyNumber();
  Assume(writer.bits >= least_bits);
  Assume(writer.low <= 2 * Ones(writer.bits));
  Assume(writer.run < uint64_t{1} << 63);
  return writer;
}

inline Stream AnyStream() {
  return {.bits = AnyNumber(), .pending = AnyByte(), .run = AnyByte()};
}

// Each value up to `most`, which is less than 64, is a path of its own: a shift
// by a number that crux knows is much easier than one by any.
inline uint32_t EachUpTo(uint32_t most) {
  uint32_t value = 0;
  for (uint32_t bit = 32; bit > 0; bit /= 2) {
    if (value + bit <= most && AnyBool()) value += bit;
  }
  return value;
}

enum Kind : uint32_t { kDecision, kBypass, kTerminate };

inline Kind EachKind() { return static_cast<Kind>(EachUpTo(2)); }

// How much of the range the less likely value of a decision has.
inline uint32_t AnyPart(uint32_t range) {
  uint32_t less_likely = AnyUpTo(range - 2);
  Assume(less_likely >= 2);
  return less_likely;
}

inline bool Read(Kind kind, CabacReaderState &reader, uint32_t less_likely) {
  if (kind == kDecision) return ReadCabacPart(reader, less_likely);
  if (kind == kBypass) return ReadCabacBypass(reader);
  return ReadCabacTerminate(reader);
}

inline CabacReaderState AnyReader(uint32_t ahead) {
  CabacReaderState reader = {
      .value = AnyNumber(), .range = AnyUpTo(510), .ahead = ahead};
  Assume(reader.range >= 256);
  Assume(reader.value < uint64_t{reader.range} << ahead);
  return reader;
}

}  // namespace refold

#endif  // REFOLD_CORE_PROOF_CABAC_INVARIANT_H_
