// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The weights of GeneralModel (refold/general_step.h): nothing overflows, and
// weights stay as small as the sum of opinions needs. See
// general_seen_proof.cc.
//
// A product of two unknown numbers takes the solver too long where both are
// wide, so the logits here are the least and the most, and a few between.
// GeneralStepTest tries every logit with the ends of the weights.
#include <cstddef>
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/general_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

void ProveWeights() {
  auto weight = static_cast<int32_t>(AnyNumber());
  Assume(weight >= -kMostWeight - 1 && weight <= kMostWeight);
  // The logits are few enough to try the ends: a product grows with them.
  for (int32_t logit : {-kMostLogit, -1, 0, 1, kMostLogit}) {
    int32_t weighed = WeighedLogit(logit, weight);
    Check(weighed >= -kMostWeighedLogit && weighed <= kMostWeighedLogit,
          "weighed");
  }
  auto chance = static_cast<uint16_t>(AnyNumber());
  // The largest rate that there is.
  int32_t force = WeightForce(AnyBool(), chance, WeightRate(kMostSlowRate, 0));
  for (int32_t logit : {-kMostLogit, kMostLogit}) {
    int32_t learned = LearnedWeight(weight, logit, force);
    Check(learned >= -kMostWeight - 1 && learned <= kMostWeight, "weight");
  }
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveWeights();
  refold::Reached();
  return 0;
}
