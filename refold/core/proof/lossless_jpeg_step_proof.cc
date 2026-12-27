// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How lossless JPEG writes a distance (refold/lossless_jpeg_step.h).
//
// Claim: every sample comes back from its distance, whatever it was foreseen
// as, and the distance has no more bits than are written of it. Of any distance
// that a damaged stream may have, there is a sample.
//
// Taken for granted: the Huffman codes and the order of the bits, which
// lossless_jpeg_test.cc looks at. A mistake there loses no data: a tile is
// written again before it is let go, and the reader compares a CRC-32.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/lossless_jpeg_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// Of all samples that are so many bits from the one that was foreseen. The
// number is known, so that solvers need not shift by one that is not; together
// they are all samples.
void ProveDistances(uint32_t bits, bool is_less) {
  auto foreseen = static_cast<uint16_t>(AnyNumber());
  uint32_t size = 0;
  if (bits > 0) {
    size = 1U << (bits - 1);
    if (bits < kMostJpegBits) {
      size |= static_cast<uint32_t>(AnyNumber()) & (size - 1);
    }
  }
  auto sample =
      static_cast<uint16_t>(is_less ? foreseen - size : foreseen + size);
  JpegDistance distance = JpegDistanceOf(sample, foreseen);
  Check(distance.bits == bits, "bits");
  distance.bits = bits;
  Check(distance.value >> distance.bits_that_follow() == 0, "value");
  Check(JpegSampleAt(distance, foreseen) == sample, "sample");
}

void ProveDamage(uint32_t bits) {
  auto foreseen = static_cast<uint16_t>(AnyNumber());
  JpegDistance distance = {.bits = bits};
  distance.value = static_cast<uint32_t>(AnyNumber()) &
                   ((1U << distance.bits_that_follow()) - 1);
  uint16_t sample = JpegSampleAt(distance, foreseen);
  // Each distance is written in one way.
  JpegDistance again = JpegDistanceOf(sample, foreseen);
  Check(again.bits == bits && again.value == distance.value, "one-way");
}

}  // namespace
}  // namespace refold

// Each case ends the run, so that crux follows as many paths as there are cases
// and not every way through all of them.
int main() {
  for (uint32_t bits = 0; bits <= refold::kMostJpegBits; ++bits) {
    // 32,768 less is 32,768 more.
    for (bool is_less : {false, true}) {
      if (!refold::AnyBool()) continue;
      refold::ProveDistances(bits, is_less);
      return 0;
    }
    if (!refold::AnyBool()) continue;
    refold::ProveDamage(bits);
    return 0;
  }
  refold::Reached();
  return 0;
}
