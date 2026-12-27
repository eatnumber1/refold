// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The payload of a NAL unit and the unit again (refold/h264_nal.h).
//
// Claim: a unit that UnescapeNal takes comes back from EscapeNal byte for byte,
// and each payload comes back from UnescapeNal.
//
// By induction over the bytes of the payload. The invariant is that the two
// have seen the same number of zeros, and that the unescaper is not behind a
// byte that was put in. Proved: it holds at the start, and from any state in
// which it holds, the bytes up to the payload's next one, or up to the end, are
// those that the escaper makes, and it holds again.
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/core/proof/reached_part.h"
#include "refold/h264_nal.h"

namespace refold {
namespace {

using Byte = NalUnescaper::Byte;

struct Both {
  NalEscaper escapes;
  NalUnescaper unescapes;
};

// All the states that the invariant allows: they are those after none, one and
// two zeros.
Both AnyState() {
  Both both;
  for (int zeros = 0; zeros < 2; ++zeros) {
    if (AnyBool()) break;
    both.escapes.Step(0);
    both.unescapes.Step(0);
  }
  return both;
}

// Whether the two are in one of those states, and in the same: they do then
// the same with each byte that can come.
bool Invariant(Both both) {
  NalUnescaper other = both.unescapes;
  uint8_t byte = AnyByte();
  Assume(byte > 3);
  if (other.Step(byte) != Byte::kPayload) return false;
  if (both.escapes.AtEnd() == both.unescapes.CanEnd()) return false;
  // One zero more tells one zero from none.
  if (both.escapes.AtEnd()) return true;
  both.escapes.Step(0);
  both.unescapes.Step(0);
  return both.escapes.AtEnd() != both.unescapes.CanEnd();
}

// Any unit comes back, if it is taken.
void ProveUnit() {
  Both both = AnyState();
  uint8_t byte = AnyByte();
  Byte kind = both.unescapes.Step(byte);
  if (kind == Byte::kWrong) return;
  bool put_in = kind == Byte::kEscape;
  if (put_in) {
    Check(byte == 3, "put in");
    if (AnyBool()) {
      Check(both.unescapes.CanEnd() && both.escapes.AtEnd(), "end");
      return;
    }
    byte = AnyByte();
    kind = both.unescapes.Step(byte);
    if (kind == Byte::kWrong) return;
    Check(kind == Byte::kPayload, "one");
  }
  Check(both.escapes.Step(byte) == put_in, "same");
  Check(Invariant(both), "step");
  Reached();
}

// Any payload comes back.
void ProvePayload() {
  Both both = AnyState();
  if (both.escapes.AtEnd()) {
    NalUnescaper last = both.unescapes;
    Check(last.Step(3) == Byte::kEscape && last.CanEnd(), "payload's end");
  } else {
    Check(both.unescapes.CanEnd(), "payload's end");
  }
  uint8_t byte = AnyByte();
  if (both.escapes.Step(byte)) {
    Check(both.unescapes.Step(3) == Byte::kEscape, "taken out");
  }
  Check(both.unescapes.Step(byte) == Byte::kPayload, "payload");
  Check(Invariant(both), "payload's step");
  ReachedPart("reached_payload");
}

}  // namespace
}  // namespace refold

int main() {
  refold::Check(refold::Invariant({}), "start");
  if (refold::AnyBool()) {
    refold::ProveUnit();
  } else {
    refold::ProvePayload();
  }
  return 0;
}
