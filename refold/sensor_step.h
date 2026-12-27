// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arithmetic of the model of a camera's sensor (refold/sensor_model.h),
// step by step. It is apart so that it can be proven
// (refold/core/proof/sensor_step_proof.cc).
//
// Everything is done in integers that cannot overflow. Stored data depends on
// every number in here.
#ifndef REFOLD_SENSOR_STEP_H_
#define REFOLD_SENSOR_STEP_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace refold {

// A sample has at most so many bits.
inline constexpr uint32_t kSensorBits = 15;
inline constexpr int32_t kMostSensorSample = (1 << kSensorBits) - 1;

// How often a bit was 1, of 2^22, and how many bits there were.
class SensorCounter {
 public:
  static constexpr uint32_t kMostCount = 400;

  constexpr SensorCounter() = default;
  constexpr SensorCounter(uint32_t chance, uint32_t count)
      : bits_(chance << kCountBits | count) {}

  constexpr uint32_t chance() const { return bits_ >> kCountBits; }
  constexpr uint32_t count() const { return bits_ & ((1U << kCountBits) - 1); }

  // Of 65,536, for the arithmetic coder. Neither bit costs more than 11 bits.
  constexpr uint16_t ForCoder() const {
    return static_cast<uint16_t>(
        std::clamp<uint32_t>(chance() >> 6, 32, 65'536 - 32));
  }
  // How far the chance moves after so many bits, of 65,536: 1 part in 1.5 more
  // than they are.
  static constexpr uint32_t RateAt(uint32_t count) {
    return (1U << 17) / (2 * count + 3);
  }
  // Moves the chance towards `bit`.
  constexpr void Learn(bool bit) {
    uint32_t to_go = bit ? kOne - chance() : chance();
    auto move =
        static_cast<uint32_t>((uint64_t{to_go} * RateAt(count())) >> 16);
    uint32_t now = bit ? chance() + move : chance() - move;
    *this = SensorCounter(now, std::min(count() + 1, kMostCount));
  }

 private:
  static constexpr uint32_t kCountBits = 10;
  static constexpr uint32_t kOne = (1U << 22) - 1;
  // Nothing was seen, and the chance is a half.
  uint32_t bits_ = 1U << 31;
};
static_assert(sizeof(SensorCounter) == 4);

// What is foreseen of a sample: the sample, and how wrong that will be, as one
// of kSensorScales steps of an eighth of an octave.
inline constexpr uint32_t kSensorScales = 128;
// `error` is in units of a 32nd.
constexpr uint32_t SensorScaleOf(uint32_t error) {
  uint64_t more = uint64_t{error} + 1;
  auto octave = static_cast<uint32_t>(std::bit_width(more)) - 1;
  uint64_t eighth = octave >= 3 ? more >> (octave - 3) : more << (3 - octave);
  return std::min(octave * 8 + static_cast<uint32_t>(eighth & 7),
                  kSensorScales - 1);
}

// Of how many bits the steps are in which the distance from what was foreseen
// is written: the least of which 1.3 steps are no less than the error.
constexpr uint32_t SensorStepBits(uint32_t scale) {
  // 32 * 1.3 is 41.6, and more than 41 is scale 43.
  constexpr uint32_t kFirst = 43;
  return scale < kFirst ? 0 : (scale - kFirst) / 8 + 1;
}
inline constexpr uint32_t kMostSensorStepBits =
    SensorStepBits(kSensorScales - 1);

// How far a sample is from what was foreseen: from 0 upwards on either side.
struct SensorDistance {
  bool is_less = false;
  uint32_t away = 0;
};

constexpr SensorDistance SensorDistanceOf(int32_t sample, int32_t foreseen) {
  bool is_less = sample < foreseen;
  return {.is_less = is_less,
          .away = static_cast<uint32_t>(is_less ? foreseen - 1 - sample
                                                : sample - foreseen)};
}
constexpr int32_t SensorSampleAt(const SensorDistance &distance,
                                 int32_t foreseen) {
  auto away = static_cast<int32_t>(distance.away);
  // Damaged data may say anything.
  return (distance.is_less ? foreseen - 1 - away : foreseen + away) &
         kMostSensorSample;
}

// The choices that a distance is written as.
//
// `coder` has Bit(bit, node), which says what the choice is by a number below
// kSensorNodes, and Plain(value, count) for the lowest `count` bits, of which
// nothing is foreseen. Both return what they are given when they write, and
// what was written when they read.
inline constexpr uint32_t kSensorNodes = 64;
inline constexpr uint32_t kMostSensorSteps = 20;

template <typename Coder>
constexpr SensorDistance CodeSensorDistance(Coder &coder,
                                            const SensorDistance &distance,
                                            uint32_t step_bits) {
  bool is_less = coder.Bit(distance.is_less, 0);
  uint32_t side = is_less ? 1 : 0;
  uint32_t away = distance.away;
  uint32_t steps = 0;
  while (steps < kMostSensorSteps &&
         coder.Bit((away >> step_bits) > steps, 2 + 2 * steps + side)) {
    ++steps;
  }
  if (steps == kMostSensorSteps) {
    return {.is_less = is_less, .away = coder.Plain(away, kSensorBits)};
  }
  uint32_t coded = steps;
  uint32_t left = step_bits;
  // The first two bits below a step can be foreseen a little.
  bool half = false;
  if (left > 0) {
    --left;
    half =
        coder.Bit((away >> left & 1) != 0, 44 + 2 * std::min(steps, 3U) + side);
    coded = coded << 1 | (half ? 1U : 0U);
  }
  if (left > 0) {
    --left;
    bool quarter = coder.Bit((away >> left & 1) != 0,
                             52 + (steps > 0 ? 4 : 0) + (half ? 2 : 0) + side);
    coded = coded << 1 | (quarter ? 1U : 0U);
  }
  if (left > 0) coded = coded << left | coder.Plain(away, left);
  return {.is_less = is_less, .away = coded};
}

// 8 times the square root of a number, rounded: how the noise of a sensor grows
// with the light. It is of every fourth sample.
inline constexpr size_t kSensorLights = 4096;
constexpr std::array<int16_t, kSensorLights> MakeSensorNoise() {
  std::array<int16_t, kSensorLights> noise = {};
  uint32_t root = 0;
  for (uint32_t i = 0; i < kSensorLights; ++i) {
    // 16 times the root, so that half of it can be rounded.
    uint32_t square = 256 * (4 * i + 2);
    while ((root + 1) * (root + 1) <= square) ++root;
    noise[i] = static_cast<int16_t>((root + 1) / 2);
  }
  return noise;
}
inline constexpr std::array<int16_t, kSensorLights> kSensorNoise =
    MakeSensorNoise();

}  // namespace refold

#endif  // REFOLD_SENSOR_STEP_H_
