// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "refold/bit_coder.h"
#include "refold/choice_coder.h"
#include "refold/choice_number.h"
#include "refold/core/encoding.h"
#include "refold/sensor_step.h"

namespace refold {
namespace {

// How many samples a row has before its first and behind its last one.
constexpr size_t kMargin = 24;
constexpr size_t kLanes = 8;
constexpr size_t kSampleRows = kSensorNeighbours / kLanes;
constexpr size_t kErrorRows = kSensorErrors / kLanes;
// Where the 8 samples of each row begin, if the sample's column is kMargin.
constexpr std::array<size_t, kSampleRows> kSampleStarts = {
    kMargin - 8, kMargin - 3, kMargin - 4, kMargin - 3, kMargin - 4};
constexpr std::array<size_t, kErrorRows> kErrorStarts = {
    kMargin - 8, kMargin - 3, kMargin - 4};
// Where the places under other lenses are: how many rows above, and where their
// 8 samples begin. Lenses are 14.3 samples apart, and the rows of lenses, of
// which every other one is moved by half a lens, 12.4.
constexpr size_t kLensPlaces = kLensNeighbours / kLanes;
constexpr std::array<size_t, kLensPlaces> kLensUp = {0,  1,  2,  11, 11,
                                                     12, 12, 13, 13};
constexpr std::array<size_t, kLensPlaces> kLensStarts = {
    kMargin - 18, kMargin - 18, kMargin - 18, kMargin - 11, kMargin + 4,
    kMargin - 11, kMargin + 4,  kMargin - 11, kMargin + 4};
constexpr size_t kMostLensUp = kLensUp.back();
// What is taken for the error of a row that there is not, and the largest one,
// in quarters.
constexpr int16_t kFirstError = 64;
constexpr int32_t kMostError = 8191;
// The scale's constant is times this.
constexpr int32_t kScaleConstant = 16;

// What the weights of a sound model may come to.
constexpr int32_t kMostWeights = 8 << kSensorWeightBits;
constexpr int32_t kMostScaleWeights = 32 << kSensorScaleBits;
constexpr int32_t kMostMore = 1 << 26;
// So nothing below passes 2^31: neighbours and guesses are less than 2^15
// apart, and errors less than 2^13.
static_assert(int64_t{kMostWeights} * kMostSensorSample +
                  (int64_t{kMostSensorSample} << kSensorWeightBits) +
                  kMostMore <=
              INT32_MAX);
static_assert(int64_t{kMostScaleWeights} * kMostError + INT16_MAX * 2048LL <=
              INT32_MAX);

using Lanes = std::array<int16_t, kLanes>;

// What is in a row around a sample's column, which is at kMargin.
using Window = std::span<const int16_t, 2 * kMargin>;
// The rows of samples and errors that a sample is foreseen from: its own, and
// those above it.
struct Around {
  std::array<Window, kSampleRows> samples;
  std::array<Window, kErrorRows> errors;
  // Of samples, and of use only with lenses.
  std::array<Window, kLensPlaces> lens;
};

template <size_t kFrom>
Lanes LanesAt(Window window) {
  Lanes lanes;
  std::ranges::copy(window.template subspan<kFrom, kLanes>(), lanes.begin());
  return lanes;
}

// Calls `use` with the index of each row and its 8 samples or errors.
template <const auto &kStarts, typename Windows, typename Use>
void ForLanes(const Windows &windows, Use use) {
  [&]<size_t... kRow>(std::index_sequence<kRow...>) {
    (use(kRow, LanesAt<kStarts[kRow]>(windows[kRow])), ...);
  }(std::make_index_sequence<kStarts.size()>());
}

// The products of all pairs, added up.
int32_t Weigh(const Lanes &lanes, std::span<const int16_t, kLanes> weights) {
  int32_t sum = 0;
  // Only for speed.
#pragma clang loop vectorize_width(8)
  for (size_t i = 0; i < kLanes; ++i) {
    sum += int32_t{lanes[i]} * weights[i];
  }
  return sum;
}

Lanes Less(Lanes lanes, int32_t guess) {
  for (int16_t &lane : lanes) lane = static_cast<int16_t>(lane - guess);
  return lanes;
}

int32_t Apart(int16_t a, int16_t b) { return std::abs(int32_t{a} - b); }

// What a sample is foreseen as.
struct Foreseen {
  size_t set = 0;
  int32_t guess = 0;
  int32_t noise = 0;
  int32_t unrest = 0;
  // Of 512.
  int32_t sample = 0;
  // In 32nds.
  uint32_t scale = 0;
};

// How much a sample's neighbours differ, and how wrong they were foreseen, in
// 16ths of the noise.
int32_t UnrestAt(const Around &around, int32_t noise) {
  constexpr size_t kAt = kMargin;
  const auto &[e0, e1, e2] = around.errors;
  int32_t errors =
      e0[kAt - 1] + e0[kAt - 2] + e1[kAt - 1] + e1[kAt] + e1[kAt + 1] +
      e2[kAt] + ((e1[kAt - 2] + e1[kAt + 2] + e2[kAt - 1] + e2[kAt + 1]) >> 1) +
      2;
  const auto &[s0, s1, s2, s3, s4] = around.samples;
  // Only samples of one colour are compared.
  int32_t steps = Apart(s0[kAt - 2], s2[kAt - 2]) +
                  Apart(s2[kAt], s2[kAt - 2]) + Apart(s2[kAt], s2[kAt + 2]) +
                  Apart(s1[kAt - 1], s1[kAt + 1]) +
                  Apart(s0[kAt - 1], s0[kAt - 3]) + Apart(s1[kAt], s3[kAt]);
  return (errors + 2 * steps) * 16 / (noise + 8);
}

template <bool kHasLenses>
Foreseen Foresee(const SensorModel &model, const Around &around, size_t y,
                 size_t x) {
  Foreseen foreseen;
  int32_t guess = around.samples[0][kMargin - 2];
  if (y >= 2) guess = (guess + around.samples[2][kMargin]) >> 1;
  foreseen.guess = guess;
  foreseen.noise = kSensorNoise[static_cast<size_t>(
      std::clamp<int32_t>((guess - model.black) >> 2, 0, kSensorLights - 1))];
  if (y < 2) {
    foreseen.set = kSensorClasses + y;
  } else {
    foreseen.unrest = UnrestAt(around, foreseen.noise);
    while (foreseen.set < model.limits.size() &&
           foreseen.unrest > model.limits[foreseen.set]) {
      ++foreseen.set;
    }
    if (kHasLenses && y < kMostLensUp) foreseen.set = kSensorSets;
  }
  const SensorWeights &weights =
      model.weights[foreseen.set][(y & 1) * 2 + (x & 1)];
  int32_t sample = (guess << kSensorWeightBits) + weights.more;
  ForLanes<kSampleStarts>(around.samples, [&](size_t row, Lanes lanes) {
    sample +=
        Weigh(Less(lanes, guess),
              std::span(weights.samples).subspan(row * kLanes).first<kLanes>());
  });
  if constexpr (kHasLenses) {
    ForLanes<kLensStarts>(around.lens, [&](size_t place, Lanes lanes) {
      sample += Weigh(
          Less(lanes, guess),
          std::span(weights.lens).subspan(place * kLanes).first<kLanes>());
    });
  }
  foreseen.sample =
      std::clamp(sample, 0, kMostSensorSample << kSensorWeightBits);
  int32_t scale = foreseen.noise * weights.errors[kSensorErrors] +
                  kScaleConstant * weights.errors[kSensorErrors + 1];
  ForLanes<kErrorStarts>(around.errors, [&](size_t row, Lanes lanes) {
    scale += Weigh(
        lanes, std::span(weights.errors).subspan(row * kLanes).first<kLanes>());
  });
  // Errors are in quarters, so this is 8 times as fine.
  foreseen.scale =
      static_cast<uint32_t>(std::max(scale, 0)) >> (kSensorScaleBits - 3);
  return foreseen;
}

int32_t ErrorOf(int32_t sample, const Foreseen &foreseen) {
  return std::min(
      std::abs(sample * 4 - (foreseen.sample >> (kSensorWeightBits - 2))),
      kMostError);
}

// Rows of samples or of errors, with a margin at both ends, of which the last
// ones are kept.
class KeptRows {
 public:
  // `kept` is more than the most that `up` may be.
  KeptRows(size_t width, size_t kept, int32_t none)
      : kept_(kept),
        stride_(width + 2 * kMargin),
        rows_(kept * stride_),
        none_(stride_, static_cast<int16_t>(none)) {}

  std::span<int16_t> Row(size_t y) {
    return std::span(rows_).subspan(y % kept_ * stride_, stride_);
  }
  // What stands for the row so many above row `y`: if there is none, the last
  // one before it that has the same colours, or else the other row above.
  std::span<const int16_t> Above(size_t y, size_t up) {
    while (up > y && up > 2) up -= 2;
    if (up > y && up == 2) up = 1;
    if (up > y) return none_;
    return Row(y - up);
  }

 private:
  size_t kept_;
  size_t stride_;
  std::vector<int16_t> rows_;
  std::vector<int16_t> none_;
};

// Before a row's first sample are, for each colour, the first ones of `from`.
void FillBefore(std::span<const int16_t> from, std::span<int16_t> row) {
  std::array<int16_t, 2> first = {from[kMargin], from[kMargin + 1]};
  for (size_t i = 1; i <= kMargin; ++i) row[kMargin - i] = first[i & 1];
}
void FillAfter(std::span<int16_t> row) {
  size_t end = row.size() - kMargin;
  for (size_t i = 0; i < kMargin; ++i) row[end + i] = row[end - 2 + (i & 1)];
}

// Goes through all samples in their order. `next` is given what a sample is
// foreseen as and returns the sample.
template <bool kHasLenses, typename Next>
void WalkWith(const SensorModel &model, size_t width, size_t rows, Next next) {
  KeptRows samples(width, kHasLenses ? kMostLensUp + 1 : kSampleRows,
                   model.black);
  KeptRows errors(width, kErrorRows, kFirstError);
  for (size_t y = 0; y < rows; ++y) {
    std::span<int16_t> own_samples = samples.Row(y);
    std::span<int16_t> own_errors = errors.Row(y);
    FillBefore(samples.Above(y, 2), own_samples);
    FillBefore(errors.Above(y, 2), own_errors);
    std::array<std::span<const int16_t>, kSampleRows> sample_rows;
    for (size_t i = 0; i < kSampleRows; ++i) {
      sample_rows[i] = i == 0 ? own_samples : samples.Above(y, i);
    }
    std::array<std::span<const int16_t>, kErrorRows> error_rows;
    for (size_t i = 0; i < kErrorRows; ++i) {
      error_rows[i] = i == 0 ? own_errors : errors.Above(y, i);
    }
    std::array<std::span<const int16_t>, kLensPlaces> lens_rows;
    if constexpr (kHasLenses) {
      for (size_t i = 0; i < kLensPlaces; ++i) {
        lens_rows[i] =
            kLensUp[i] == 0 ? own_samples : samples.Above(y, kLensUp[i]);
      }
    } else {
      lens_rows.fill(own_samples);
    }
    for (size_t x = 0; x < width; ++x) {
      auto window = [&](std::span<const int16_t> row) {
        return row.subspan(x).first<2 * kMargin>();
      };
      Around around = {
          .samples = {window(sample_rows[0]), window(sample_rows[1]),
                      window(sample_rows[2]), window(sample_rows[3]),
                      window(sample_rows[4])},
          .errors = {window(error_rows[0]), window(error_rows[1]),
                     window(error_rows[2])},
          .lens = {window(lens_rows[0]), window(lens_rows[1]),
                   window(lens_rows[2]), window(lens_rows[3]),
                   window(lens_rows[4]), window(lens_rows[5]),
                   window(lens_rows[6]), window(lens_rows[7]),
                   window(lens_rows[8])}};
      Foreseen foreseen = Foresee<kHasLenses>(model, around, y, x);
      int32_t sample = next(y, x, foreseen, around);
      own_samples[kMargin + x] = static_cast<int16_t>(sample);
      own_errors[kMargin + x] = static_cast<int16_t>(ErrorOf(sample, foreseen));
    }
    // For the rows below, both ends go on.
    FillBefore(own_samples, own_samples);
    FillBefore(own_errors, own_errors);
    FillAfter(own_samples);
    FillAfter(own_errors);
  }
}

template <typename Next>
void Walk(const SensorModel &model, size_t width, size_t rows, Next next) {
  if (model.has_lenses) {
    WalkWith<true>(model, width, rows, next);
  } else {
    WalkWith<false>(model, width, rows, next);
  }
}

// Writes or reads the choices of samples, whose chances it learns.
class SampleCoder {
 public:
  explicit SampleCoder(BitCoder coder)
      : coder_(std::move(coder)),
        counters_(size_t{kSensorScales} * kParts * kSensorNodes) {}

  // Returns the sample that was written.
  int32_t Code(int32_t sample, const Foreseen &foreseen) {
    uint32_t scale = SensorScaleOf(foreseen.scale);
    uint32_t step_bits = SensorStepBits(scale);
    // Where steps are small it matters where between two samples it is.
    auto part = static_cast<uint32_t>(foreseen.sample) >>
                    (kSensorWeightBits - kPartBits) &
                (kParts - 1);
    if (step_bits >= 3) part = 0;
    choices_ = std::span(counters_)
                   .subspan((size_t{scale} * kParts + part) * kSensorNodes)
                   .first<kSensorNodes>();
    int32_t whole = foreseen.sample >> kSensorWeightBits;
    return SensorSampleAt(
        CodeSensorDistance(*this, SensorDistanceOf(sample, whole), step_bits),
        whole);
  }

  std::vector<uint8_t> Finish() { return coder_.Finish(); }

  // For CodeSensorDistance.
  bool Bit(bool bit, uint32_t node) {
    SensorCounter &counter = choices_[node];
    bit = coder_.Code(bit, counter.ForCoder());
    counter.Learn(bit);
    return bit;
  }
  uint32_t Plain(uint32_t value, uint32_t count) {
    return CodeBits(*this, value, count);
  }
  bool PlainBit(bool bit) { return coder_.Code(bit, 1U << 15); }

 private:
  static constexpr uint32_t kPartBits = 3;
  static constexpr uint32_t kParts = 1U << kPartBits;

  BitCoder coder_;
  std::vector<SensorCounter> counters_;
  // Those of the sample at hand.
  std::span<SensorCounter> choices_;
};

// Small numbers of either sign as small ones of one.
uint32_t Folded(int32_t value) {
  return static_cast<uint32_t>(value) << 1 ^
         static_cast<uint32_t>(value < 0 ? -1 : 0);
}
int32_t Unfolded(uint32_t value) {
  return static_cast<int32_t>(value >> 1 ^ (0U - (value & 1)));
}

constexpr uint32_t kModelTableBits = 14;

// Writes the model, or reads it into `model`.
void CodeModel(ChoiceCoder &coder, SensorModel &model) {
  auto code = [&]<typename Number>(Number &number, uint32_t kind,
                                   uint32_t context) {
    number = static_cast<Number>(
        Unfolded(coder.Number(Folded(int32_t{number}), kind, context)));
  };
  model.zeros = coder.Bits(model.zeros, 4);
  code(model.black, 0, 0);
  for (int32_t &limit : model.limits) code(limit, 2, 0);
  for (auto &set : std::span(model.weights)
                       .first(model.has_lenses ? kLensSets : kSensorSets)) {
    for (SensorWeights &weights : set) {
      for (uint32_t i = 0; i < kSensorNeighbours; ++i) {
        code(weights.samples[i], 4, i);
      }
      if (model.has_lenses) {
        for (uint32_t i = 0; i < kLensNeighbours; ++i) {
          code(weights.lens[i], 10, i);
        }
      }
      code(weights.more, 6, 0);
      for (uint32_t i = 0; i < kSensorScaleTerms; ++i) {
        code(weights.errors[i], 8, i);
      }
    }
  }
}

bool IsSound(const SensorModel &model) {
  if (model.zeros > 15 || model.black < 0 || model.black > kMostSensorSample) {
    return false;
  }
  for (const auto &set : model.weights) {
    for (const SensorWeights &weights : set) {
      if (!weights.AreSound()) return false;
    }
  }
  return true;
}

absl::Status Damaged() {
  return absl::DataLossError("Damaged samples of a sensor");
}

}  // namespace

bool SensorWeights::AreSound() const {
  int32_t sum = 0;
  for (int16_t weight : samples) sum += std::abs(int32_t{weight});
  for (int16_t weight : lens) sum += std::abs(int32_t{weight});
  int32_t error_sum = 0;
  for (size_t i = 0; i < kSensorErrors; ++i) {
    error_sum += std::abs(int32_t{errors[i]});
  }
  return sum <= kMostWeights && error_sum <= kMostScaleWeights &&
         more >= -kMostMore && more <= kMostMore;
}

std::string WriteSensorChunk(const SensorModel &model, size_t width,
                             std::span<const uint16_t> samples) {
  ChoiceCoder front(kModelTableBits);
  SensorModel written = model;
  CodeModel(front, written);
  std::vector<uint8_t> model_bytes = front.Finish();

  SampleCoder coder{BitCoder()};
  Walk(model, width, samples.size() / width,
       [&](size_t y, size_t x, const Foreseen &foreseen, const Around &) {
         int32_t sample = samples[y * width + x] >> model.zeros;
         return coder.Code(sample, foreseen);
       });
  std::vector<uint8_t> sample_bytes = coder.Finish();

  std::string chunk;
  AppendText(chunk, std::string(model_bytes.begin(), model_bytes.end()));
  chunk.append(sample_bytes.begin(), sample_bytes.end());
  return chunk;
}

absl::StatusOr<std::vector<uint16_t>> ReadSensorChunk(std::string_view chunk,
                                                      size_t width, size_t rows,
                                                      bool has_lenses) {
  if (width < 2 || width > kMostSensorWidth ||
      rows > kMostSensorSamples / width) {
    return Damaged();
  }
  Decoder decoder = {.left = chunk};
  std::string_view model_bytes = decoder.Text();
  if (!decoder.ok) return Damaged();
  ChoiceCoder front(kModelTableBits, bedrock::BlobOf(model_bytes));
  SensorModel model = {.has_lenses = has_lenses};
  CodeModel(front, model);
  if (!IsSound(model)) return Damaged();

  std::vector<uint16_t> samples(width * rows);
  SampleCoder coder{BitCoder(bedrock::BlobOf(decoder.left))};
  Walk(model, width, rows,
       [&](size_t y, size_t x, const Foreseen &foreseen, const Around &) {
         int32_t sample = coder.Code(0, foreseen);
         samples[y * width + x] = static_cast<uint16_t>(sample << model.zeros);
         return sample;
       });
  return samples;
}

void VisitSensorSamples(const SensorModel &model, size_t width,
                        std::span<const uint16_t> samples, size_t every,
                        absl::FunctionRef<void(const SensorPlace &)> see) {
  Walk(model, width, samples.size() / width,
       [&](size_t y, size_t x, const Foreseen &foreseen, const Around &around) {
         int32_t sample = samples[y * width + x] >> model.zeros;
         if (foreseen.set < kSensorClasses && (x + 2 * y) % every != 0) {
           return sample;
         }
         SensorPlace place = {
             .set = foreseen.set,
             .colour = (y & 1) * 2 + (x & 1),
             .sample = sample,
             .guess = foreseen.guess,
             .noise = foreseen.noise,
             .unrest = foreseen.unrest,
             .error = ErrorOf(sample, foreseen),
             .scale = static_cast<int32_t>(foreseen.scale / 8),
         };
         ForLanes<kSampleStarts>(around.samples, [&](size_t row, Lanes lanes) {
           std::ranges::copy(
               Less(lanes, foreseen.guess),
               std::span(place.neighbours).subspan(row * kLanes).begin());
         });
         if (model.has_lenses) {
           ForLanes<kLensStarts>(around.lens, [&](size_t row, Lanes lanes) {
             std::ranges::copy(
                 Less(lanes, foreseen.guess),
                 std::span(place.lens).subspan(row * kLanes).begin());
           });
         }
         ForLanes<kErrorStarts>(around.errors, [&](size_t row, Lanes lanes) {
           std::ranges::copy(
               lanes, std::span(place.errors).subspan(row * kLanes).begin());
         });
         see(place);
         return sample;
       });
}

}  // namespace refold
