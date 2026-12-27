// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runs between the files of a GameCube disc (GapRun,
// refold/gamecube_map.h).
//
// Claim: in a run of any length that says it is padding, each byte is the
// disc's padding, and in one that says it is one byte repeated, each is that
// byte. So no byte of an image is left out that the map does not make again.
//
// By induction over the bytes, for one place `k` in the run that may be any.
// Proved: the invariant holds for a run of one byte; a step keeps it, whether
// the new byte is the one at k or another; and a byte that the run does not
// take changes nothing.
//
// Taken for granted: the padding that the split compares with is that which a
// rebuild makes, as both ask one function with the same numbers; and that the
// scan in gamecube_disc.cc gives a run its own place and kind, which its tests
// show.
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/gamecube_map.h"

namespace refold {
namespace {

// What the image has at k, and what the disc's padding would be there.
struct Place {
  uint64_t k = 0;
  uint8_t actual = 0;
  uint8_t padding = 0;
};

bool Invariant(const GapRun &run, Place place) {
  if (run.size == 0 || (!run.is_padding && !run.is_fill)) return false;
  if (place.k >= run.size) return true;
  return (!run.is_padding || place.actual == place.padding) &&
         (!run.is_fill || place.actual == run.byte);
}

void Prove() {
  Place place = {.k = AnyNumber(), .actual = AnyByte(), .padding = AnyByte()};
  Place first = {.k = 0, .actual = place.actual, .padding = place.padding};
  Check(Invariant(GapRun::Start(first.actual, first.padding), first), "base");

  GapRun run = {.size = AnyNumber(),
                .byte = AnyByte(),
                .is_padding = AnyBool(),
                .is_fill = AnyBool()};
  Assume(run.size < kMaxGameCubeBytes);
  Assume(Invariant(run, place));
  GapRun before = run;
  bool is_k = place.k == run.size;
  uint8_t actual = is_k ? place.actual : AnyByte();
  uint8_t padding = is_k ? place.padding : AnyByte();
  if (!run.Step(actual, padding)) {
    Check(run.size == before.size && run.byte == before.byte &&
              run.is_padding == before.is_padding &&
              run.is_fill == before.is_fill,
          "refused");
    return;
  }
  Check(run.size == before.size + 1, "longer");
  Check(Invariant(run, place), "step");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
