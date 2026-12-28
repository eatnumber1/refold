// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stores the samples of a camera's sensor in much less than they take, and
// gives them back exactly. Neighbours on a sensor lie behind filters of
// different colours, and most of a sample is noise. So what counts is to
// foresee a sample from many around it, and to know how wrong that will be.
//
// A chunk of rows is stored by itself. The weights with which its samples are
// foreseen are found by who writes it, with whatever effort (refold/
// sensor_fit.h), and stored in front. The reader only adds and multiplies
// integers.
//
// Stored data depends on every number in the .cc file, but not on how weights
// are found.
#ifndef REFOLD_SENSOR_MODEL_H_
#define REFOLD_SENSOR_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace refold {

// What a sample is foreseen from: 8 samples in its own row before it, and 8 of
// each of the 4 rows above it.
inline constexpr size_t kSensorNeighbours = 40;
// In a camera with a small lens over every 14 or so samples, as Lytro's have,
// what a sample is under its lens counts for more than what is beside it. So
// it is foreseen from 8 samples more in each of 9 places: around where it would
// be under the lens before its own, and under the two above.
inline constexpr size_t kLensNeighbours = 72;
// What its error is foreseen from: those of 8 samples in each of 3 rows, the
// noise that light has, and a constant.
inline constexpr size_t kSensorErrors = 24;
inline constexpr size_t kSensorScaleTerms = kSensorErrors + 2;
// Samples are sorted by how much their neighbours differ, beyond what light's
// noise explains. The first two rows are apart, as they have few neighbours.
inline constexpr size_t kSensorClasses = 4;
inline constexpr size_t kSensorSets = kSensorClasses + 2;
// With lenses, so are the rows that have none above.
inline constexpr size_t kLensSets = kSensorSets + 1;
// The colours of a filter repeat every 2 rows and 2 columns.
inline constexpr size_t kSensorColours = 4;

// Weights are of 512, and those of errors of 128.
inline constexpr int kSensorWeightBits = 9;
inline constexpr int kSensorScaleBits = 7;

struct SensorWeights {
  // Of the neighbours' differences from a first guess, and what is added, of
  // 512 too.
  std::array<int16_t, kSensorNeighbours> samples = {};
  // Only with lenses.
  std::array<int16_t, kLensNeighbours> lens = {};
  int32_t more = 0;
  std::array<int16_t, kSensorScaleTerms> errors = {};

  // Whether nothing can overflow with them.
  bool AreSound() const;
};

struct SensorModel {
  // Whether there are lenses, as above. This is not stored in the chunk.
  bool has_lenses = false;
  // Every sample has this many zeros at its end, which are left out.
  uint32_t zeros = 0;
  // The sample that no light makes.
  int32_t black = 0;
  // From where on a sample is of the next class.
  std::array<int32_t, kSensorClasses - 1> limits = {};
  // The first index says the class, or the row plus kSensorClasses. The last
  // set is only with lenses.
  std::array<std::array<SensorWeights, kSensorColours>, kLensSets> weights = {};
};

// Neither may be larger, or the chunk is refused.
inline constexpr size_t kMostSensorWidth = size_t{1} << 16;
inline constexpr size_t kMostSensorSamples = size_t{1} << 26;

// `samples` are whole rows of `width`, 2 or more, and none is larger than
// kMostSensorSample when model.zeros bits are left out, which are zero.
// `model` is sound.
std::string WriteSensorChunk(const SensorModel &model, size_t width,
                             std::span<const uint16_t> samples);
// kDataLoss if it is damaged in a way that shows. Otherwise damaged data gives
// other samples.
absl::StatusOr<std::vector<uint16_t>> ReadSensorChunk(std::string_view chunk,
                                                      size_t width, size_t rows,
                                                      bool has_lenses = false);

// For who looks for a model: what it says of a sample.
struct SensorPlace {
  size_t set = 0;
  size_t colour = 0;
  // Without its zeros, as everything here is.
  int32_t sample = 0;
  // The first guess, and the noise that its light has.
  int32_t guess = 0;
  int32_t noise = 0;
  // How much the neighbours differ, which model.limits sorts.
  int32_t unrest = 0;
  // In units of a quarter: how wrong the sample is foreseen, and how wrong it
  // was said to be.
  int32_t error = 0;
  int32_t scale = 0;
  // The neighbours' differences from the guess, and their errors.
  std::array<int16_t, kSensorNeighbours> neighbours = {};
  std::array<int16_t, kLensNeighbours> lens = {};
  std::array<int16_t, kSensorErrors> errors = {};
};
// `see` gets each of the rows that have sets of their own, and of the others
// those where
// (column + 2 * row) % every is 0.
void VisitSensorSamples(const SensorModel &model, size_t width,
                        std::span<const uint16_t> samples, size_t every,
                        absl::FunctionRef<void(const SensorPlace &)> see);

}  // namespace refold

#endif  // REFOLD_SENSOR_MODEL_H_
