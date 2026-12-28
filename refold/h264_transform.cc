// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_transform.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "refold/h264_headers.h"
#include "refold/h264_prediction.h"
#include "refold/h264_transform_step.h"

namespace refold {
namespace {

int32_t Cut(int64_t value) {
  return static_cast<int32_t>(
      std::clamp<int64_t>(value, -kH264MostScaled, kH264MostScaled));
}

// value * scale * 2 to the power of (sixth - from), rounded.
int32_t Scale(int64_t value, int32_t scale, int32_t sixth, int32_t from) {
  int64_t product = value * scale;
  if (sixth >= from) return Cut(product * (int64_t{1} << (sixth - from)));
  int32_t shift = from - sixth;
  return Cut((product + (int64_t{1} << (shift - 1))) >> shift);
}

// Which list stands for each that is not there: the one before it of the same
// kind, or for the first of a kind that of `fallback`.
H264Scaling Complete(const std::optional<H264Scaling> &scaling,
                     const H264Scaling &fallback) {
  if (!scaling.has_value()) return fallback;
  H264Scaling all = *scaling;
  for (size_t i = 0; i < 6; ++i) {
    if (all.small[i].has_value()) continue;
    all.small[i] = i % 3 == 0 ? fallback.small[i] : all.small[i - 1];
  }
  for (size_t i = 0; i < 2; ++i) {
    if (!all.large[i].has_value()) all.large[i] = fallback.large[i];
  }
  return all;
}

// Transforms the values that are `step` apart.
template <size_t kSize>
void InPlace(
    std::array<int32_t, kSize> (*transform)(const std::array<int32_t, kSize> &),
    std::span<int32_t> at, size_t step) {
  std::array<int32_t, kSize> in = {};
  for (size_t i = 0; i < kSize; ++i) in[i] = at[i * step];
  std::array<int32_t, kSize> out = transform(in);
  for (size_t i = 0; i < kSize; ++i) at[i * step] = out[i];
}

template <size_t kSize>
void Add(
    std::array<int32_t, kSize> (*transform)(const std::array<int32_t, kSize> &),
    std::array<int32_t, kSize * kSize> &values, uint32_t bits,
    const H264Area &block) {
  for (size_t i = 0; i < kSize; ++i) {
    InPlace(transform, std::span(values).subspan(i * kSize), 1);
  }
  for (size_t i = 0; i < kSize; ++i) {
    InPlace(transform, std::span(values).subspan(i), kSize);
  }
  int32_t most = (1 << bits) - 1;
  for (size_t y = 0; y < kSize; ++y) {
    std::span<uint16_t> row = block.Row(y);
    for (size_t x = 0; x < kSize; ++x) {
      int32_t sample = row[x] + ((values[y * kSize + x] + 32) >> 6);
      row[x] = static_cast<uint16_t>(std::clamp(sample, 0, most));
    }
  }
}

}  // namespace

H264Scales MakeH264Scales(const H264Sequence &sequence,
                          const H264Parameters &parameters) {
  // normAdjust, by the place in the block (8.5.9).
  static constexpr std::array<std::array<uint8_t, 3>, 6> kSmall = {
      {{10, 16, 13},
       {11, 18, 14},
       {13, 20, 16},
       {14, 23, 18},
       {16, 25, 20},
       {18, 29, 23}}};
  static constexpr std::array<std::array<uint8_t, 6>, 6> kLarge = {
      {{20, 18, 32, 19, 25, 24},
       {22, 19, 35, 21, 28, 26},
       {26, 23, 42, 24, 33, 31},
       {28, 25, 45, 26, 35, 33},
       {32, 28, 51, 30, 40, 38},
       {36, 32, 58, 34, 46, 43}}};
  static constexpr std::array<std::array<uint8_t, 4>, 4> kLargePlaces = {
      {{0, 3, 4, 3}, {3, 1, 5, 1}, {4, 5, 2, 5}, {3, 1, 5, 1}}};

  H264Scaling flat;
  for (auto &list : flat.small) list.emplace().fill(16);
  for (auto &list : flat.large) list.emplace().fill(16);
  // The sequence's first lists of a kind stand for the standard's own (rule A
  // of table 7-2), and the parameters' for the sequence's, if it has any (B).
  H264Scaling scaling = Complete(sequence.scaling, H264DefaultScaling());
  if (!sequence.scaling.has_value()) scaling = flat;
  scaling = Complete(parameters.scaling, parameters.scaling.has_value() &&
                                                 !sequence.scaling.has_value()
                                             ? H264DefaultScaling()
                                             : scaling);

  H264Scales scales;
  for (size_t kind = 0; kind < 6; ++kind) {
    // Complete leaves out none.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    const auto &weights = *scaling.small[kind];
    for (size_t remainder = 0; remainder < 6; ++remainder) {
      for (size_t i = 0; i < 16; ++i) {
        size_t place = kH264Zigzag4x4[i];
        size_t odd = place % 4 % 2 + place / 4 % 2;
        size_t which = odd == 0 ? 0 : odd == 2 ? 1 : 2;
        scales.small[kind][remainder][place] =
            weights[i] * kSmall[remainder][which];
      }
    }
  }
  for (size_t kind = 0; kind < 2; ++kind) {
    // Complete leaves out none.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    const auto &weights = *scaling.large[kind];
    for (size_t remainder = 0; remainder < 6; ++remainder) {
      for (size_t i = 0; i < 64; ++i) {
        size_t place = kH264Zigzag8x8[i];
        scales.large[kind][remainder][place] =
            weights[i] *
            kLarge[remainder][kLargePlaces[place / 8 % 4][place % 4]];
      }
    }
  }
  return scales;
}

int32_t H264ChromaQuantizer(int32_t luma, int32_t offset, uint32_t bits) {
  static constexpr std::array<uint8_t, 22> kHigh = {
      29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36,
      36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39};
  int32_t least = -6 * static_cast<int32_t>(bits - 8);
  int32_t index = static_cast<int32_t>(
      std::clamp<int64_t>(int64_t{luma} + offset, least, 51));
  return index < 30 ? index : kHigh[static_cast<size_t>(index - 30)];
}

std::array<int32_t, 16> TransformH264LumaDc(std::span<const int32_t, 16> values,
                                            const H264Scales &scales,
                                            int32_t quantizer) {
  std::array<int32_t, 16> all = {};
  for (size_t i = 0; i < 16; ++i) all[kH264Zigzag4x4[i]] = Cut(values[i]);
  for (size_t i = 0; i < 4; ++i)
    InPlace(H264Hadamard4, std::span(all).subspan(i * 4), 1);
  for (size_t i = 0; i < 4; ++i)
    InPlace(H264Hadamard4, std::span(all).subspan(i), 4);
  int32_t scale = scales.small[0][static_cast<size_t>(quantizer % 6)][0];
  for (int32_t &value : all) value = Scale(value, scale, quantizer / 6, 6);
  return all;
}

std::array<int32_t, 8> TransformH264ChromaDc(std::span<const int32_t> values,
                                             const H264Scales &scales,
                                             size_t kind, int32_t quantizer) {
  std::array<int32_t, 8> all = {};
  if (values.size() == 4) {
    int32_t a = Cut(values[0]);
    int32_t b = Cut(values[1]);
    int32_t c = Cut(values[2]);
    int32_t d = Cut(values[3]);
    all = {a + b + c + d, a - b + c - d, a + b - c - d, a - b - c + d};
    int32_t scale = scales.small[kind][static_cast<size_t>(quantizer % 6)][0];
    // Not rounded (8.5.11.2).
    for (int32_t &value : all) {
      value =
          Cut((int64_t{value} * scale * (int64_t{1} << quantizer / 6)) >> 5);
    }
    return all;
  }
  // Those of 4:2:2 stand in 4 rows of 2, in an order of their own (8.5.11.1).
  static constexpr std::array<uint8_t, 8> kPlaces = {0, 2, 1, 4, 6, 3, 5, 7};
  for (size_t i = 0; i < 8; ++i) all[kPlaces[i]] = Cut(values[i]);
  for (size_t column = 0; column < 2; ++column)
    InPlace(H264Hadamard4, std::span(all).subspan(column), 2);
  for (size_t row = 0; row < 4; ++row) {
    int32_t left = all[row * 2];
    int32_t right = all[row * 2 + 1];
    all[row * 2] = left + right;
    all[row * 2 + 1] = left - right;
  }
  int32_t higher = quantizer + 3;
  int32_t scale = scales.small[kind][static_cast<size_t>(higher % 6)][0];
  for (int32_t &value : all) value = Scale(value, scale, higher / 6, 6);
  return all;
}

void AddH264Block4x4(std::span<const int32_t, 16> values,
                     std::optional<int32_t> dc, const H264Scales &scales,
                     size_t kind, int32_t quantizer, uint32_t bits,
                     const H264Area &block) {
  const auto &scale = scales.small[kind][static_cast<size_t>(quantizer % 6)];
  std::array<int32_t, 16> all = {};
  for (size_t i = 0; i < 16; ++i) {
    size_t place = kH264Zigzag4x4[i];
    all[place] = Scale(values[i], scale[place], quantizer / 6, 4);
  }
  if (dc.has_value()) all[0] = *dc;
  Add(H264Transform4, all, bits, block);
}

void AddH264Block8x8(std::span<const int32_t, 64> values,
                     const H264Scales &scales, size_t kind, int32_t quantizer,
                     uint32_t bits, const H264Area &block) {
  const auto &scale = scales.large[kind][static_cast<size_t>(quantizer % 6)];
  std::array<int32_t, 64> all = {};
  for (size_t i = 0; i < 64; ++i) {
    size_t place = kH264Zigzag8x8[i];
    all[place] = Scale(values[i], scale[place], quantizer / 6, 6);
  }
  Add(H264Transform8, all, bits, block);
}

}  // namespace refold
