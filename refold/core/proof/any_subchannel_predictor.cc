// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// In place of refold/subchannel_predictor.cc in a proof: any predictor. All of
// its state is one number here, `place_.age`. What it predicts is any function
// of the state and the kind, and its next state any function of the state and
// the sector. The kind that it finds best is any of the three.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/core/proof/any_function.h"
#include "refold/core/proof/harness.h"
#include "refold/subchannel_predictor.h"

namespace refold {
namespace {

constexpr size_t kStateBytes = 4;

AnyFunction<kStateBytes + 1, kSubchannelBytes, 4> any_prediction;
AnyFunction<kStateBytes + kSubchannelBytes, kStateBytes, 3> any_state;

void PutState(uint32_t state, std::span<uint8_t, kStateBytes> out) {
  out[0] = static_cast<uint8_t>(state);
  out[1] = static_cast<uint8_t>(state >> 8);
  out[2] = static_cast<uint8_t>(state >> 16);
  out[3] = static_cast<uint8_t>(state >> 24);
}

}  // namespace

SubchannelSector SubchannelPredictor::Predict(SubchannelKind kind) const {
  std::array<uint8_t, kStateBytes + 1> input;
  PutState(place_.age, std::span(input).first<kStateBytes>());
  input[kStateBytes] = static_cast<uint8_t>(kind);
  return any_prediction(input);
}

SubchannelKind SubchannelPredictor::KindOf(
    std::span<const uint8_t, kSubchannelBytes> /*actual*/) const {
  uint8_t kind = AnyByte();
  Assume(kind < kSubchannelKinds);
  return static_cast<SubchannelKind>(kind);
}

void SubchannelPredictor::Update(
    std::span<const uint8_t, kSubchannelBytes> actual) {
  // The rest of what a predictor has: clang asks that all of it is used.
  has_place_ = false;
  is_pause_ = false;
  numbers_ = {};
  std::array<uint8_t, kStateBytes + kSubchannelBytes> input;
  PutState(place_.age, std::span(input).first<kStateBytes>());
  std::ranges::copy(actual, std::span(input).subspan<kStateBytes>().begin());
  std::array<uint8_t, kStateBytes> state = any_state(input);
  place_.age = static_cast<uint32_t>(state[0]) |
               static_cast<uint32_t>(state[1]) << 8 |
               static_cast<uint32_t>(state[2]) << 16 |
               static_cast<uint32_t>(state[3]) << 24;
}

}  // namespace refold
