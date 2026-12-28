// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a sample of sound is written (refold/sound_step.h).
//
// Claim: every sample comes back from its distance, whatever it was foreseen
// as, and its distance fits in the bits that there are for one. Of a distance
// that nobody wrote, as in damaged data, it makes some sample. The errors and
// scales stay in their ranges, so whoever reads computes what the writer did,
// and looks nothing up outside of a table.
//
// Taken for granted: that a distance comes back from its choices, and that the
// reader asks for each as the writer gave it; sound_step_test.cc tries every
// distance in steps of every size, which are no more than three million. A
// coder gives back the bits it was given, as long as it is asked with the same
// chances: coder_range_proof.cc. That a sample is foreseen alike by both, the
// code says: they share it, and it takes only samples that both have. What it
// does with floating point no solver here can follow; exact_float_test.cc and
// sound_model_test.cc compare it with integers.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/sound_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

int32_t AnySound() {
  return static_cast<int32_t>(AnyNumber() & 0xFFFF) + kLeastSound;
}

void ProveSample() {
  int32_t sample = AnySound();
  SoundGuess guess(static_cast<int32_t>(static_cast<uint32_t>(AnyNumber())));
  int32_t foreseen = guess.nearest();
  Check(foreseen >= kLeastSound && foreseen <= kMostSound, "guess");
  Check(guess.rest() < 4, "rest");
  Check(guess.ErrorOf(sample) <= kMostSoundError, "error");
  SoundDistance distance = SoundDistanceOf(sample, foreseen);
  Check(distance.away < 1U << kSoundDistanceBits, "away");
  Check(SoundSampleAt(distance, foreseen) == sample, "sample");
  // What damaged data may say.
  distance = {.is_less = AnyBool(), .away = static_cast<uint32_t>(AnyNumber())};
  int32_t read = SoundSampleAt(distance, foreseen);
  Check(read >= kLeastSound && read <= kMostSound, "in-range");
}

void ProveScale() {
  auto error = static_cast<uint32_t>(AnyNumber());
  if (error > kMostSoundError << 6) return;
  uint32_t scale = SoundScaleOf(error);
  Check(scale < kSoundScales, "scale");
  Check(SoundStepBits(scale) <= kMostSoundStepBits, "step-bits");
}

// `value` is what the errors were before, which no more than their largest one
// can make of it.
void ProveError(uint32_t rate) {
  auto value = static_cast<uint32_t>(AnyNumber());
  auto quarters = static_cast<uint32_t>(AnyNumber());
  if (value > kMostSoundError << 6 || quarters > kMostSoundError) return;
  SoundError error(rate, value);
  error.Learn(quarters);
  uint32_t target = quarters << 6;
  Check(target > value ? error.value() >= value && error.value() <= target
                       : error.value() <= value && error.value() >= target,
        "not-past");
}

}  // namespace
}  // namespace refold

// Each case ends the run, so that crux follows as many paths as there are cases
// and not every way through all of them.
int main() {
  for (uint32_t rate : refold::kSoundErrorRates) {
    if (!refold::AnyBool()) continue;
    refold::ProveError(rate);
    return 0;
  }
  if (refold::AnyBool()) {
    refold::ProveScale();
    return 0;
  }
  refold::ProveSample();
  refold::Reached();
  return 0;
}
