// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a sample of sound is written for the deep archive (refold/sound_split.h).
//
// Claim: whatever the sample was foreseen as, and in steps of any size, each
// split has samples on both of its sides, and the one that is written stays
// among those that it may be. So these become fewer each time, and when one is
// left it is that sample. No choice has a number beyond the last, so the reader
// looks nothing up outside of a table.
//
// This is shown by induction: of the search as it begins, and that each split
// leaves it as it was claimed to be. Both sides have a sample, so any answers,
// as damaged data gives them, are the answers for some sample, and the claim is
// of them too. The reader, who does not know the sample, asks for what the
// writer gave: the search is told nothing but the answers.
//
// Taken for granted: that a coder gives back the bits it was given, as long as
// it is asked with the same chances (coder_range_proof.cc). Those are made with
// floating point, which no solver here can follow; sound_model_test.cc compares
// it with integers.
#include <cstdint>

#include "refold/core/proof/harness.h"
#include "refold/sound_step.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/sound_split.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

int32_t AnySound() {
  return static_cast<int32_t>(AnyNumber() & 0xFFFF) + kLeastSound;
}

bool HasIt(const SoundSearch &search, int32_t sample) {
  return search.low() <= sample && sample - search.low() < search.size();
}

void ProveBeginning() {
  auto step_bits = static_cast<uint32_t>(AnyNumber());
  if (step_bits > kMostSoundStepBits) return;
  SoundSearch search(AnySound(), step_bits);
  Check(search.IsRight(), "begins-right");
  Check(HasIt(search, AnySound()), "begins-with-it");
}

struct AnyNumbers {
  int32_t Whole() { return static_cast<int32_t>(Natural()); }
  uint32_t Natural() { return static_cast<uint32_t>(AnyNumber()); }
  bool Bool() { return AnyBool(); }
};

void ProveSplit() {
  AnyNumbers numbers;
  SoundSearch search(numbers);
  int32_t sample = AnySound();
  Assume(search.IsRight());
  Assume(HasIt(search, sample));
  if (search.is_found()) {
    Check(search.low() == sample, "sample");
    return;
  }
  Check(search.node() < kSoundSplitNodes, "node");
  SoundSplit split = search.split();
  Check(split.low == search.low() && split.high - split.low == search.size(),
        "all-of-them");
  Check(split.low < split.middle && split.middle < split.high, "two-sides");
  int32_t size = search.size();
  search.Learn(sample >= split.middle);
  Check(search.IsRight(), "stays-right");
  Check(HasIt(search, sample), "keeps-it");
  Check(search.size() < size, "fewer");
}

}  // namespace
}  // namespace refold

int main() {
  if (refold::AnyBool()) {
    refold::ProveBeginning();
    return 0;
  }
  refold::ProveSplit();
  refold::Reached();
  return 0;
}
