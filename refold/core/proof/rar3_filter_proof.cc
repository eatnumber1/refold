// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of RAR's filters (refold/rar3_filter_steps.h).
//
// Claim: what ApplyRarFilter makes of any bytes is undone to them again, but
// for the uses of filters that rar3_filters.h names. For all filters but those
// of calls it holds the other way around too.
//
// By induction over the steps. Proved, for any input:
// - The distance of each call, at any place below 2^31, comes back.
// - For Itanium see rar3_bundle_proof.cc.
// - Red and blue do, both ways, as long as green is the same.
// - A byte that is packed as the difference to one foreseen does, both ways,
//   and leaves the predictors of both ways in the same state. Which predictor
//   it is does not matter: it is any function of its state here, and its next
//   state any function of the state and the byte.
//
// Taken for granted: the loops around them go the same way in both directions.
// They look for calls at bytes that they do not change, change no green, take
// channels and colours in the same order, and a predictor looks at nothing but
// bytes that both ways have by then.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/core/proof/any_function.h"
#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/rar3_filter_steps.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

void ProveCall() {
  auto distance = static_cast<uint32_t>(AnyNumber());
  auto place = static_cast<uint32_t>(AnyNumber());
  Assume(place < kRar3Negative);
  Check(UndoRar3Call(ApplyRar3Call(distance, place), place) == distance,
        "call");
}

void ProveColour() {
  uint8_t colour = AnyByte();
  uint8_t green = AnyByte();
  bool first = AnyBool();
  uint8_t moved = MoveRar3Colour(colour, green, first);
  Check(MoveRar3Colour(moved, green, !first) == colour, "colour");
}

// Of two bytes of state.
AnyFunction<2, 3, 2> any_prediction;
AnyFunction<4, 2, 2> any_state;

class AnyPredictor {
 public:
  explicit AnyPredictor(std::array<uint8_t, 2> state) : state_(state) {}

  // It may change its state here.
  uint8_t Predict() {
    std::array<uint8_t, 3> next = any_prediction(state_);
    state_ = {next[0], next[1]};
    return next[2];
  }
  void Update(uint8_t predicted, uint8_t value) {
    const std::array<uint8_t, 4> input = {state_[0], state_[1], predicted,
                                          value};
    state_ = any_state(input);
  }
  bool Same(const AnyPredictor &other) const {
    return ((state_[0] ^ other.state_[0]) | (state_[1] ^ other.state_[1])) == 0;
  }

 private:
  std::array<uint8_t, 2> state_;
};

void ProveByte() {
  AnyPredictor packs({AnyByte(), AnyByte()});
  AnyPredictor unpacks = packs;
  uint8_t byte = AnyByte();
  bool first = AnyBool();
  uint8_t moved = MoveRar3Byte(packs, byte, first);
  Check(MoveRar3Byte(unpacks, moved, !first) == byte, "byte");
  Check(packs.Same(unpacks), "learned-the-same");
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveCall();
  refold::ProveColour();
  refold::ProveByte();
  refold::Reached();
  return 0;
}
