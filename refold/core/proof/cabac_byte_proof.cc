// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A byte that TakeCabacByte takes out is the stream's, whatever carry comes
// later. What it is for is in cabac_step_proof.cc.
#include <cstdint>

#include "refold/core/proof/cabac_invariant.h"
#include "refold/core/proof/harness.h"
#include "refold/h264_cabac.h"

namespace refold {
namespace {

// A byte that is taken out, between two steps or after the last.
void ProveByte() {
  bool ended = AnyBool();
  CabacWriterState writer = AnyWriter(ended ? 8 : 24, 56);
  uint64_t slack = ended ? 1 : writer.range;
  uint64_t offset = AnyNumber();
  Stream stream = AnyStream();
  Assume(Invariant(writer, offset, slack, stream));
  Stream before = stream;
  bool had_pending = writer.has_pending;
  uint64_t run = writer.run;

  CabacBytes out = TakeCabacByte(writer);
  uint8_t top = static_cast<uint8_t>(stream.bits >> writer.bits);
  stream.bits &= Ones(writer.bits);
  if (out.any) {
    Check(had_pending && out.first == before.pending, "first");
    Check(out.run == run && (run == 0 || out.rest == before.run), "run");
  } else {
    Check(!had_pending || (writer.run == run + 1 && top == before.run), "kept");
  }
  if (out.any || !had_pending) {
    Check(writer.has_pending && writer.run == 0, "new");
    stream.pending = top;
    // Of a run that has no byte: what it would be.
    stream.run = static_cast<uint8_t>(
        0xFF + (writer.low + offset > Ones(writer.bits) ? 1 : 0));
  }
  Check(Invariant(writer, offset, slack, stream), "byte");
  if (ended && writer.bits == 0) {
    // CabacWriter::Terminate puts these out as they are.
    Check(writer.has_pending && writer.pending == stream.pending, "last");
    Check(writer.run == 0 || stream.run == 0xFF, "last run");
  }
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveByte();
  return 0;
}
