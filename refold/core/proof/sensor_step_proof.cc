// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a sample of a camera's sensor is written (refold/sensor_step.h).
//
// Claim: every sample comes back from its distance, whatever it was foreseen
// as. Of a distance that nobody wrote, as in damaged data, it makes some
// sample, and none that is out of range. The counters and scales stay in their
// ranges, so whoever reads computes what the writer did.
//
// Taken for granted: that a distance comes back from its choices, and that the
// reader asks for each as the writer gave it. crux ran out of memory on that,
// so sensor_step_test.cc tries every distance in steps of every size, which are
// no more than a million. A coder gives back the bits it was given, as long as
// it is asked with the same chances: coder_range_proof.cc. That a sample is
// foreseen alike by both, the code says: they share it, and it takes only
// samples that both have. That nothing overflows there, the static_asserts in
// sensor_model.cc say, with SensorWeights::AreSound.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/sensor_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

int32_t AnySample() {
  return static_cast<int32_t>(AnyNumber() & uint64_t{kMostSensorSample});
}

void ProveSample() {
  int32_t sample = AnySample();
  int32_t foreseen = AnySample();
  SensorDistance distance = SensorDistanceOf(sample, foreseen);
  Check(distance.away <= uint32_t{kMostSensorSample}, "away");
  Check(SensorSampleAt(distance, foreseen) == sample, "sample");
  // What damaged data may say.
  distance = {.is_less = AnyBool(),
              .away = static_cast<uint32_t>(AnyNumber()) & 0xFFFF};
  int32_t read = SensorSampleAt(distance, foreseen);
  Check(read >= 0 && read <= kMostSensorSample, "in-range");
}

// What the reader makes of damaged data is no larger than ProveSample has it.
void ProveDamage() {
  static_assert(kMostSensorSteps << kMostSensorStepBits <= 0xFFFF);
  static_assert(kMostSensorSample <= 0xFFFF);
}

void ProveScale() {
  auto error = static_cast<uint32_t>(AnyNumber());
  uint32_t scale = SensorScaleOf(error);
  Check(scale < kSensorScales, "scale");
  Check(SensorStepBits(scale) <= kMostSensorStepBits, "step-bits");
}

// A chance moves by no more than all that is left, for it moves by less than
// 65,536 parts in 65,536 of that. Solvers take minutes for products, so the
// counter itself is proven after a few numbers of bits alone.
void ProveRates() {
  for (uint32_t count = 0; count <= SensorCounter::kMostCount; ++count) {
    Check(SensorCounter::RateAt(count) < 1U << 16, "rate");
  }
}

// One that has seen `count` bits, of which any were 1.
void ProveCounter(uint32_t count) {
  constexpr uint32_t kMostChance = (1U << 22) - 1;
  auto chance = static_cast<uint32_t>(AnyNumber()) & kMostChance;
  SensorCounter counter(chance, count);
  Check(counter.chance() == chance && counter.count() == count, "counter");
  Check(counter.ForCoder() >= 32 && counter.ForCoder() <= 65'536 - 32,
        "for-coder");
  bool bit = AnyBool();
  counter.Learn(bit);
  Check(bit ? counter.chance() >= chance : counter.chance() <= chance,
        "not-past");
  Check(counter.count() ==
            (count < SensorCounter::kMostCount ? count + 1 : count),
        "counted");
}

}  // namespace
}  // namespace refold

// Each case ends the run, so that crux follows as many paths as there are cases
// and not every way through all of them.
int main() {
  for (uint32_t count : {0U, 1U, 5U, refold::SensorCounter::kMostCount}) {
    if (!refold::AnyBool()) continue;
    refold::ProveCounter(count);
    return 0;
  }
  if (refold::AnyBool()) {
    refold::ProveScale();
    return 0;
  }
  refold::ProveDamage();
  refold::ProveRates();
  refold::ProveSample();
  refold::Reached();
  return 0;
}
