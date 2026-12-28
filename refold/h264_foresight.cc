// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_foresight.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "refold/exact_float.h"
#include "refold/h264_decoder.h"
#include "refold/h264_frame.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_measures.h"
#include "refold/h264_prediction.h"
#include "refold/h264_references.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/h264_transform.h"

namespace refold {
namespace {

using h264_measures::All;
using h264_measures::Magnitude;
using h264_measures::Rough;
using h264_measures::RoughWithSign;

// Which prediction each view compares with the block's own, or what else it is.
enum View : size_t {
  // The block's prediction itself.
  kPredicted,
  // The two predictions that it is the mean of, or in intra a blend of the
  // samples around it.
  kBetweenLists,
  // By the motion of the block to the left, or in intra what was there before.
  kByLeft,
  kEdgeAbove,
  kEdgeLeft,
  kByAbove,
  // By that of the block above and to the right. Of chroma: what luma missed.
  kByCorner,
  // The motion carried on to the next and the one after of other pictures. Of
  // the second chroma plane: the coefficients of the first one.
  kFar,
  kFarther,
};

constexpr int32_t kNoVector = 999;
constexpr int32_t kAround = 6;

template <class Float>
Float Whole(int64_t value) {
  return FromWhole<Float>(static_cast<int32_t>(value));
}

template <class Float>
Float Size(Float value) {
  return value < Float(0.0F) ? Float(0.0F) - value : value;
}

template <class Float>
Float Smaller(Float one, Float other) {
  return one < other ? one : other;
}

template <class Float>
Float Limited(Float value, float most) {
  return Clamped(value, Float(-most), Float(most));
}

template <class Float>
Float LogarithmOfTwo(Float value) {
  return Logarithm(value) * Float(0x1.715476p+0F);
}

// The next whole number towards 0 of one that is at least 0.
template <class Float>
int32_t Floor(Float value) {
  int32_t whole = Nearest(Clamped(value, Float(0.0F), Float(1e6F)));
  return value < Whole<Float>(whole) ? whole - 1 : whole;
}

// 0 to 20: the size in half steps of a power of two, from 0.02 on.
template <class Float>
int32_t RoughSize(Float value) {
  value = Size(value);
  if (!(Float(0.02F) < value)) return 0;
  Float steps = LogarithmOfTwo(value * Float(50.0F)) * Float(2.0F);
  return std::min(Floor(steps + Float(1.0F)), 20);
}

// About as large as 1 for a network, and at most `most`.
template <class Float>
Float Tame(Float value, float most = 3.0F) {
  Float size = LogarithmOfTwo(Float(1.0F) + Float(4.0F) * Size(value));
  return Smaller(size * Float(0.6F), Float(most));
}
template <class Float>
Float TameOfOne(Float value) {
  Float size = LogarithmOfTwo(Float(1.0F) + value);
  return Smaller(size, Float(4.0F));
}

// Between -1.5 and 1.5.
template <class Float>
Float Squashed(Float value) {
  return value / (Float(0.7F) + Size(value)) * Float(1.5F);
}

// To the nearest, and from the middle away from 0.
int64_t DivideRounded(int64_t value, int64_t by) {
  if (by < 0) {
    value = -value;
    by = -by;
  }
  return value < 0 ? -((-value * 2 + by) / (by * 2))
                   : (value * 2 + by) / (by * 2);
}

// The cosine transforms of 2, 4 and 8, where all rows have a length of 1: how
// much coefficient `wave` has at `at`.
template <class Float>
Float Basis(size_t side, size_t wave, size_t at) {
  // Half the cosines of the 16ths of a half turn.
  static constexpr std::array<float, 9> kCosines = {
      0.5F,        0.49039264F, 0.46193977F, 0.41573481F, 0.35355339F,
      0.27778512F, 0.19134172F, 0.09754516F, 0.0F};
  static constexpr std::array<float, 3> kSizes = {2.0F, 1.41421356F, 1.0F};
  size_t half = side == 2 ? 0 : side == 4 ? 1 : 2;
  size_t angle = (2 * at + 1) * wave * (8 / side) % 32;
  if (angle > 16) angle = 32 - angle;
  float cosine = angle > 8 ? -kCosines[16 - angle] : kCosines[angle];
  if (wave == 0) cosine = kCosines[4];
  return Float(cosine) * Float(kSizes[half]);
}

// All of them, by side, wave and place.
template <class Float>
using Bases = std::array<std::array<Float, 8>, 8>;
template <class Float>
const Bases<Float> &BasesOf(size_t side) {
  static const auto kAll = [] {
    std::array<Bases<Float>, 3> all;
    for (size_t i = 0; i < 3; ++i) {
      size_t size = size_t{2} << i;
      for (size_t wave = 0; wave < size; ++wave) {
        for (size_t at = 0; at < size; ++at) {
          all[i][wave][at] = Basis<Float>(size, wave, at);
        }
      }
    }
    return all;
  }();
  return kAll[side == 2 ? 0 : side == 4 ? 1 : 2];
}

template <class Float>
void TransformRow(const std::array<Float, 8> &from, size_t side,
                  std::array<Float, 8> &to) {
  const Bases<Float> &bases = BasesOf<Float>(side);
  for (size_t wave = 0; wave < side; ++wave) {
    Float sum;
    for (size_t at = 0; at < side; ++at) sum = sum + bases[wave][at] * from[at];
    to[wave] = sum;
  }
}

int32_t RoughVector(int32_t value) {
  return value == kNoVector ? 12 : Rough(value);
}

}  // namespace

template <class Float>
H264Foresight<Float>::H264Foresight(H264Decoder &decoder, H264History &history)
    : decoder_(decoder),
      history_(history),
      head_network_(600, 1),
      signs_(size_t{5} * 3 * 64),
      late_signs_(signs_.size()),
      sizes_(signs_.size()),
      level_networks_(5, Network(64, 7)),
      sign_networks_(5, Network(64, 1)) {}

template <class Float>
void H264Foresight<Float>::Begin(const H264ParameterSets::Slice &slice) {
  slice_ = slice;
}

template <class Float>
void H264Foresight<Float>::SetPlace(const H264Place &place) {
  now_ = place.now;
  column_ = place.macroblock % slice_.sequence.width;
  row_ = place.macroblock / slice_.sequence.width;
}

template <class Float>
Float H264Foresight<Float>::Step(size_t plane) const {
  static constexpr std::array<float, 6> kSteps = {
      0.625F, 0.70153878F, 0.78745066F, 0.88388348F, 0.99212566F, 1.1136234F};
  int32_t quantizer = decoder_.quantizer();
  if (plane != 0) {
    quantizer = H264ChromaQuantizer(
        quantizer, slice_.parameters.chroma_quantizers[plane - 1],
        slice_.sequence.chroma_bits);
  }
  quantizer = std::max(quantizer + 6 * (bits(plane) - 8), 0);
  return Float(kSteps[static_cast<size_t>(quantizer % 6)]) *
         PowerOfTwo<Float>(quantizer / 6);
}

template <class Float>
template <class At>
int32_t H264Foresight<Float>::Texture(uint32_t size, At at) {
  uint64_t sum = 0;
  uint64_t squares = 0;
  for (uint32_t y = 0; y < size; ++y) {
    for (uint32_t x = 0; x < size; ++x) {
      auto sample = static_cast<uint64_t>(at(x, y));
      sum += sample;
      squares += sample * sample;
    }
  }
  // The variance and 1 more, times the square of the count.
  uint64_t count = uint64_t{size} * size;
  uint64_t value = squares * count - sum * sum + count * count;
  auto bits = static_cast<uint32_t>(std::bit_width(value));
  uint64_t top = bits > 32 ? value >> (bits - 32) : value << (32 - bits);
  // Whether it is more than the square root of two above the power of two.
  int32_t half = top * top >> 63 != 0 ? 1 : 0;
  int32_t of_count = 4 * (std::bit_width(count) - 1);
  return 2 * static_cast<int32_t>(bits - 1) + half - of_count;
}

template <class Float>
void H264Foresight<Float>::MissAround(size_t column, size_t row, uint32_t size,
                                      int32_t away, bool only_outside,
                                      Row &above, Row &left) const {
  above = {};
  left = {};
  const H264Motion &motion =
      MotionAt(frame(), column_ * 4 + column, row_ * 4 + row);
  auto x = static_cast<int32_t>((column_ * 4 + column) * 4);
  auto y = static_cast<int32_t>((row_ * 4 + row) * 4);
  auto sample = [&](int32_t at_x, int32_t at_y) {
    return Sample(0, static_cast<size_t>(at_x), static_cast<size_t>(at_y));
  };
  H264Decoder::Parts parts;
  if (row > 0 ? !only_outside : history_.above() != nullptr) {
    decoder_.Predict(motion, 0, x, y - away, size, 1, parts);
    for (int32_t i = 0; i < static_cast<int32_t>(size); ++i) {
      auto at = static_cast<size_t>(i);
      above[at] = Whole<Float>(sample(x + i, y - away) - parts.both[at]);
    }
  }
  if (column > 0 ? !only_outside : history_.left() != nullptr) {
    decoder_.Predict(motion, 0, x - away, y, 1, size, parts);
    for (int32_t i = 0; i < static_cast<int32_t>(size); ++i) {
      auto at = static_cast<size_t>(i);
      left[at] = Whole<Float>(sample(x - away, y + i) - parts.both[at * 16]);
    }
  }
}

template <class Float>
void H264Foresight<Float>::MissOfQuarters() {
  for (size_t i = 0; i < 4; ++i) {
    MissAround(i % 2 * 2, i / 2 * 2, 8, 1, true, misses_above_[i],
               misses_left_[i]);
  }
}

template <class Float>
Float H264Foresight<Float>::SizeOf(const Row &row) {
  Float sum;
  for (Float value : row) sum = sum + Size(value);
  return sum;
}

template <class Float>
void H264Foresight<Float>::Enter() {
  head_inputs_ = {};
  has_block_ = false;
  has_luma_ = 0;
}

template <class Float>
typename H264Foresight<Float>::Skip H264Foresight<Float>::OfSkip(
    const H264Place &place) {
  Enter();
  SetPlace(place);
  decoder_.ForeseeSkipped(place);
  MissOfQuarters();
  Float step = Step(0);
  Float all;
  Float most;
  for (size_t i = 0; i < 4; ++i) {
    Float miss = SizeOf(misses_above_[i]) + SizeOf(misses_left_[i]);
    all = all + miss;
    if (most < miss) most = miss;
    head_inputs_[i] = TameOfOne(miss / step * Float(0.5F)) * Float(0.6F);
  }
  H264Decoder::Parts parts;
  decoder_.Predict(MotionAt(frame(), column_ * 4 + 1, row_ * 4 + 1), 0,
                   static_cast<int32_t>(column_ * 16),
                   static_cast<int32_t>(row_ * 16), 16, 16, parts);
  int32_t between = 0;
  for (size_t i = 0; i < 256; ++i) {
    between += std::abs(parts.lists[0][i] - parts.lists[1][i]);
  }
  Float apart = Whole<Float>(between);
  int32_t texture =
      Texture(16, [&](size_t x, size_t y) { return parts.both[y * 16 + x]; });
  head_inputs_[4] = TameOfOne(apart / step * Float(1.0F / 64));
  head_inputs_[5] = Whole<Float>(texture) * Float(1.0F / 16);
  head_inputs_[6] = TameOfOne(all / step * Float(1.0F / 8)) * Float(0.6F);
  int32_t miss = RoughSize(all / step * Float(1.0F / 32));
  int32_t detail = (texture * 3 - decoder_.quantizer() * 2) / 3;
  return {.coarse = All(miss, RoughSize(apart / step * Float(1.0F / 256)) / 2,
                        detail / 3),
          .coarser = All(miss, RoughSize(most / step * Float(1.0F / 8)))};
}

template <class Float>
Float H264Foresight<Float>::OfHead(const H264Place &place, Head head,
                                   size_t at) {
  std::array<Float, kNetworkInputs> inputs;
  size_t count = 0;
  auto add = [&](Float value) { inputs[count++] = value; };
  auto add_if = [&](bool value) { add(Float(value ? 1.0F : 0.0F)); };
  for (Float value : head_inputs_) add(value);
  for (const H264Seen *seen :
       {history_.left(), history_.above(), history_.earlier(),
        history_.At(1, -1), history_.At(-1, -1)}) {
    add_if(seen == nullptr);
    if (seen == nullptr) {
      count += 5;
      continue;
    }
    const H264Macroblock &other = seen->macroblock;
    add_if(other.type == kH264Skipped);
    add_if(other.is_intra());
    add(Whole<Float>(std::popcount(other.has_ac[0])) * Float(1.0F / 16));
    add_if(other.has_8x8);
    add(Whole<Float>(other.chroma) * Float(0.5F));
  }
  const H264Macroblock &now = *place.now;
  add(Whole<Float>(decoder_.quantizer() - 20) * Float(1.0F / 15));
  add_if(slice_.header.type == H264SliceType::kB);
  add_if(slice_.header.type == H264SliceType::kI);
  add_if(now.is_intra());
  add_if(now.has_8x8);
  add(Whole<Float>(std::popcount(now.luma)) * Float(0.25F));
  add(Whole<Float>(std::popcount(now.has_ac[0])) * Float(1.0F / 16));
  if (has_block_) {
    add(Tame(edges_, 4.0F));
    add(Whole<Float>(expected_block_) * Float(1.0F / 12));
    add_if(macroblock_kind_ == 1);
    add_if(plane_ == 2);
  }
  return head_network_.Foresee(
      std::span(inputs).first(count),
      static_cast<size_t>(head) * 100 + std::min<size_t>(at, 99), 0);
}

// ---- Motion

template <class Float>
bool H264Foresight<Float>::IsKnown(int64_t column, int64_t row) const {
  return column >= 0 && row >= 0 &&
         column < int64_t{slice_.sequence.width} * 4 &&
         row < int64_t{slice_.sequence.frame_height()} * 4;
}

// What a block's motion, carried on for `distance` between pictures, makes of
// the difference that is asked for.
template <class Float>
int32_t H264Foresight<Float>::Scaled(const H264Frame &from, size_t column,
                                     size_t row, size_t list,
                                     uint32_t coordinate,
                                     int64_t distance) const {
  const H264Motion &motion = MotionAt(from, column, row);
  for (size_t i : {list, 1 - list}) {
    if (motion.references[i] < 0) continue;
    int64_t apart = int64_t{motion.orders[i]} - from.order;
    if (apart == 0) continue;
    int32_t value = coordinate == 0 ? motion.vectors[i].x : motion.vectors[i].y;
    int32_t foreseen = coordinate == 0 ? foreseen_.x : foreseen_.y;
    // Orders are 32 bits, and vectors 16.
    int64_t scaled = DivideRounded(value * distance, apart);
    return static_cast<int32_t>(std::clamp<int64_t>(scaled, -32'768, 32'767)) -
           foreseen;
  }
  return kNoVector;
}

// Looks for the vector with the least cost, from the foreseen one, from those
// around it, and in ever smaller steps.
template <class Float>
template <class Cost>
void H264Foresight<Float>::SearchFrom(H264Vector foreseen, Cost &cost) {
  auto length = [&](int32_t x, int32_t y) {
    return 2 * (Rough(x - foreseen.x) + Rough(y - foreseen.y));
  };
  std::array<int32_t, 2> best = {foreseen.x, foreseen.y};
  int64_t least = std::numeric_limits<int64_t>::max();
  auto attempt = [&](int32_t x, int32_t y) {
    int64_t now = cost(x, y) + length(x, y);
    if (now >= least) return false;
    least = now;
    best = {x, y};
    return true;
  };
  attempt(foreseen.x, foreseen.y);
  first_cost_ = least;
  for (const Tried &one : tried_) attempt(one.x, one.y);
  attempt(0, 0);
  static constexpr std::array<std::array<int32_t, 2>, 8> kWays = {
      {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, 1}, {-1, 1}, {1, -1}}};
  for (int32_t step : {16, 8, 4, 2, 1}) {
    for (int i = 0; i < 6; ++i) {
      std::array<int32_t, 2> from = best;
      bool is_better = false;
      for (const std::array<int32_t, 2> &way : kWays) {
        if (attempt(from[0] + way[0] * step, from[1] + way[1] * step)) {
          is_better = true;
        }
      }
      if (!is_better) break;
    }
  }
  has_found_ = true;
  found_ = {.x = static_cast<int16_t>(std::clamp(best[0], -32'768, 32'767)),
            .y = static_cast<int16_t>(std::clamp(best[1], -32'768, 32'767))};
  cost_ = least;
}

// Looks for the vector under which the reference continues best what is known
// around the part; or, for the second list, for the one that looks most like
// what the first list predicts.
template <class Float>
void H264Foresight<Float>::Search(const H264Place &place) {
  has_found_ = false;
  tried_.clear();
  fits_.clear();
  size_t list = place.list;
  const H264Frame &here = frame();
  size_t column = column_ * 4 + place.column;
  size_t row = row_ * 4 + place.row;
  const H264Motion &now = MotionAt(here, column, row);
  const std::vector<H264Reference> &references = decoder_.references(list);
  const H264Frame &from =
      *references[static_cast<size_t>(now.references[list])].frame;
  bool is_second = list == 1 && now.references[0] >= 0;
  bool has_above = place.row == 0 && history_.above() != nullptr;
  bool has_left = place.column == 0 && history_.left() != nullptr;
  if (!is_second && !has_above && !has_left) return;

  auto x = static_cast<int32_t>(column * 4);
  auto y = static_cast<int32_t>(row * 4);
  uint32_t width = place.columns * 4;
  uint32_t height = place.rows * 4;
  auto depth = static_cast<uint32_t>(bits(0));
  auto sample = [&](const H264Frame &other, int32_t at_x, int32_t at_y,
                    uint32_t columns, uint32_t rows,
                    H264Decoder::Samples16 &to) {
    SampleH264Luma(
        other.planes[0], at_x, at_y, depth,
        {.samples = to, .stride = 16, .width = columns, .height = rows});
  };
  H264Decoder::Samples16 first;
  if (is_second) {
    sample(
        *decoder_.references(0)[static_cast<size_t>(now.references[0])].frame,
        x * 4 + now.vectors[0].x, y * 4 + now.vectors[0].y, width, height,
        first);
  }
  // Far outside of the picture all is the same.
  auto picture_width = static_cast<int32_t>(here.planes[0].width);
  auto picture_height = static_cast<int32_t>(here.planes[0].height);
  auto cost = [&](int32_t vector_x, int32_t vector_y) -> int64_t {
    vector_x =
        std::clamp(vector_x, -(x + 40) * 4, (picture_width - x + 24) * 4);
    vector_y =
        std::clamp(vector_y, -(y + 40) * 4, (picture_height - y + 24) * 4);
    H264Decoder::Samples16 other;
    int64_t sum = 0;
    if (is_second) {
      sample(from, x * 4 + vector_x, y * 4 + vector_y, width, height, other);
      for (size_t i = 0; i < height; ++i) {
        for (size_t j = 0; j < width; ++j) {
          sum += std::abs(other[i * 16 + j] - first[i * 16 + j]);
        }
      }
      sum /= 2;
    }
    auto add = [&](int32_t columns_before, int32_t rows_before,
                   uint32_t columns, uint32_t rows) {
      sample(from, (x - columns_before) * 4 + vector_x,
             (y - rows_before) * 4 + vector_y, columns, rows, other);
      for (size_t i = 0; i < rows; ++i) {
        for (size_t j = 0; j < columns; ++j) {
          sum += std::abs(other[i * 16 + j] -
                          Sample(0, static_cast<size_t>(x - columns_before) + j,
                                 static_cast<size_t>(y - rows_before) + i));
        }
      }
    };
    if (has_above) add(0, 4, width, 4);
    if (has_left) add(4, 0, 4, height);
    return sum >> (depth - 8);
  };

  // Where to look first.
  int64_t distance = int64_t{from.order} - here.order;
  auto candidate = [&](const H264Frame &other, size_t at_x, size_t at_y) {
    if (!IsKnown(static_cast<int64_t>(at_x), static_cast<int64_t>(at_y))) {
      return;
    }
    const H264Motion &motion = MotionAt(other, at_x, at_y);
    for (size_t i = 0; i < 2; ++i) {
      if (motion.references[i] < 0) continue;
      int64_t apart = int64_t{motion.orders[i]} - other.order;
      if (apart == 0) continue;
      auto scaled = [&](int16_t value) {
        return static_cast<int32_t>(
            std::clamp<int64_t>(value * distance / apart, -32'768, 32'767));
      };
      tried_.push_back({.x = scaled(motion.vectors[i].x),
                        .y = scaled(motion.vectors[i].y),
                        .weights = {}});
    }
  };
  if (has_left) candidate(here, column - 1, row);
  if (has_above) {
    candidate(here, column, row - 1);
    candidate(here, column + place.columns - 1, row - 1);
  }
  bool is_b = slice_.header.type == H264SliceType::kB;
  const H264Frame &beside = is_b ? *decoder_.references(1)[0].frame : from;
  candidate(beside, column + place.columns / 2, row + place.rows / 2);
  SearchFrom(foreseen_, cost);

  // How likely each vector around the best and the foreseen one is: by its
  // length, and by how much more it costs than others do by chance.
  tried_.clear();
  uint32_t area = (is_second ? width * height / 2 : 0) +
                  (has_above ? 4 * width : 0) + (has_left ? 4 * height : 0);
  Float samples = Whole<Float>(area);
  Float noise = SquareRoot(samples) *
                (Float(0.4F) * Step(0) *
                     PowerOfTwo<Float>(8 - static_cast<int32_t>(depth)) +
                 Whole<Float>(cost_) / samples);
  auto put = [&](int32_t vector_x, int32_t vector_y) {
    int32_t difference_x = vector_x - foreseen_.x;
    int32_t difference_y = vector_y - foreseen_.y;
    int32_t bits = std::bit_width(Magnitude(difference_x)) +
                   std::bit_width(Magnitude(difference_y));
    Float length = Float(-1.2F) * Whole<Float>(bits);
    Float more = Whole<Float>(cost_ - cost(vector_x, vector_y)) / noise;
    tried_.push_back({.x = difference_x,
                      .y = difference_y,
                      .weights = {Exponential(length + more),
                                  Exponential(length + more * Float(3.0F))}});
  };
  auto around = [&](int32_t size, auto visit) {
    for (int32_t j = -size; j <= size; ++j) {
      for (int32_t i = -size; i <= size; ++i) visit(i, j);
    }
  };
  around(kAround,
         [&](int32_t i, int32_t j) { put(found_.x + i, found_.y + j); });
  around(2, [&](int32_t i, int32_t j) {
    int32_t vector_x = foreseen_.x + i;
    int32_t vector_y = foreseen_.y + j;
    if (std::abs(vector_x - found_.x) > kAround ||
        std::abs(vector_y - found_.y) > kAround) {
      put(vector_x, vector_y);
    }
  });
}

template <class Float>
typename H264Foresight<Float>::Motion H264Foresight<Float>::OfMotion(
    const H264Place &place, uint32_t coordinate, int32_t horizontal) {
  if (coordinate == 0) {
    foreseen_ = decoder_.ForeseeMotion(place);
    Search(place);
  }
  size_t list = place.list;
  const H264Frame &here = frame();
  size_t column = column_ * 4 + place.column;
  size_t row = row_ * 4 + place.row;
  int8_t reference = MotionAt(here, column, row).references[list];
  const H264Frame &from =
      *decoder_.references(list)[static_cast<size_t>(reference)].frame;
  int64_t distance = int64_t{from.order} - here.order;
  auto scaled = [&](const H264Frame &other, size_t at_x, size_t at_y) {
    if (!IsKnown(static_cast<int64_t>(at_x), static_cast<int64_t>(at_y))) {
      return kNoVector;
    }
    return Scaled(other, at_x, at_y, list, coordinate, distance);
  };
  int32_t left = history_.left() == nullptr
                     ? kNoVector
                     : scaled(here, column_ * 4 - 1, row);
  int32_t above = history_.above() == nullptr
                      ? kNoVector
                      : scaled(here, column, row_ * 4 - 1);
  int32_t corner = history_.At(1, -1) == nullptr
                       ? kNoVector
                       : scaled(here, column_ * 4 + 4, row_ * 4 - 1);
  bool is_b = slice_.header.type == H264SliceType::kB;
  const H264Frame &beside = is_b ? *decoder_.references(1)[0].frame : from;
  int32_t before =
      scaled(beside, column + place.columns / 2, row + place.rows / 2);
  int32_t after = scaled(beside, column + place.columns, row + place.rows);

  // One for each value, of all that were tried and are still possible.
  fits_.clear();
  for (const Tried &one : tried_) {
    if (coordinate == 1 && one.x != horizontal) continue;
    int32_t value = coordinate == 0 ? one.x : one.y;
    auto found = std::ranges::find(fits_, value, &Fit::value);
    if (found == fits_.end()) {
      fits_.push_back({.value = value, .weights = one.weights});
      continue;
    }
    for (size_t i = 0; i < 2; ++i) {
      found->weights[i] = found->weights[i] + one.weights[i];
    }
  }

  int32_t sum = 0;
  int32_t count = 0;
  int32_t least = std::numeric_limits<int32_t>::max();
  int32_t most = std::numeric_limits<int32_t>::min();
  for (int32_t value : {left, above, corner, before}) {
    if (value == kNoVector) continue;
    sum += std::abs(value);
    ++count;
    least = std::min(least, value);
    most = std::max(most, value);
  }
  int32_t spread = count == 0 ? 12 : Rough(most - least);
  int32_t mean = count == 0 ? 12 : Rough(sum / count);
  int32_t other = coordinate == 0 ? 0 : Rough(horizontal);
  Motion motion;
  motion.sizes = {
      All(RoughVector(left), RoughVector(above), RoughVector(before)),
      All(spread, mean, other),
      All(RoughVector(before), RoughVector(corner), RoughVector(after), other)};
  int32_t found = 70;
  int32_t sureness = 9;
  int32_t beside_found = 10;
  if (has_found_) {
    int32_t difference =
        coordinate == 0 ? found_.x - foreseen_.x : found_.y - foreseen_.y;
    found = std::clamp(difference, -60, 60);
    int64_t gain = (first_cost_ - cost_) * 8 / std::max<int64_t>(cost_, 1);
    sureness = std::min(
        Rough(static_cast<int32_t>(std::min<int64_t>(gain, 1'000'000))), 8);
  }
  if (coordinate == 1) {
    int32_t was = has_found_ ? found_.x - foreseen_.x : 0;
    beside_found = std::clamp(horizontal - was, -9, 9);
  }
  motion.found = {All(found, sureness / 2), All(found, beside_found)};
  auto with_sign = [](int32_t value) {
    return value == kNoVector ? 30 : RoughWithSign(value);
  };
  motion.near = {with_sign(before), with_sign(left), with_sign(above),
                 with_sign(corner)};
  return motion;
}

// The logit of a 1 by the fits that `still` says are possible, where `one` says
// which of them have a 1.
template <class Float>
template <class Still, class One>
typename H264Foresight<Float>::Opinions H264Foresight<Float>::Odds(Still still,
                                                                   One one) {
  if (fits_.empty()) return {};
  std::array<std::array<Float, 2>, 2> sums;
  for (std::array<Float, 2> &sum : sums) sum.fill(Float(1e-6F));
  for (const Fit &fit : fits_) {
    if (!still(fit.value)) continue;
    std::array<Float, 2> &sum = sums[one(fit.value) ? 1 : 0];
    for (size_t i = 0; i < 2; ++i) sum[i] = sum[i] + fit.weights[i];
  }
  for (size_t i = 0; i < 2; ++i) {
    odds_[i] = Limited(Logarithm(sums[1][i] / sums[0][i]), 7.0F) * Float(0.7F);
  }
  return odds_;
}

template <class Float>
typename H264Foresight<Float>::Opinions H264Foresight<Float>::OfMotionSize(
    uint32_t bits) {
  auto size = [](int32_t value) {
    return static_cast<uint32_t>(std::bit_width(Magnitude(value)));
  };
  return Odds([&](int32_t value) { return size(value) >= bits; },
              [&](int32_t value) { return size(value) > bits; });
}

template <class Float>
typename H264Foresight<Float>::Opinions H264Foresight<Float>::OfMotionBit(
    uint32_t upper, uint32_t rest) {
  return Odds(
      [&](int32_t value) { return Magnitude(value) >> (rest + 1) == upper; },
      [&](int32_t value) { return (Magnitude(value) >> rest & 1) != 0; });
}

template <class Float>
typename H264Foresight<Float>::Opinions H264Foresight<Float>::OfMotionSign(
    uint32_t magnitude) {
  return Odds([&](int32_t value) { return Magnitude(value) == magnitude; },
              [](int32_t value) { return value < 0; });
}

// ---- What comes before the coefficients

// Which way the edges beside the block run.
template <class Float>
std::array<uint32_t, 2> H264Foresight<Float>::OfMode(const H264Place &place) {
  SetPlace(place);
  uint32_t column = kH264Columns[place.block];
  uint32_t row = kH264Rows[place.block];
  size_t size = place.now->has_8x8 ? 8 : 4;
  // The directions of the modes, by their numbers, as parts of 1024. The mean
  // has none.
  static constexpr std::array<std::array<int32_t, 2>, 9> kWays = {
      {{0, 1024},
       {1024, 0},
       {0, 0},
       {-724, 724},
       {724, 724},
       {458, 916},
       {916, 458},
       {-458, 916},
       {-916, 458}}};
  std::array<int64_t, 9> ways = {};
  // How the samples change at one place, and along what.
  auto add = [&](size_t x, size_t y) {
    auto at = [&](size_t columns, size_t rows) {
      return Sample(0, x + columns - 1, y + rows - 1);
    };
    int32_t across =
        at(2, 0) + 2 * at(2, 1) + at(2, 2) - at(0, 0) - 2 * at(0, 1) - at(0, 2);
    int32_t down =
        at(0, 2) + 2 * at(1, 2) + at(2, 2) - at(0, 0) - 2 * at(1, 0) - at(2, 0);
    if (across == 0 && down == 0) return;
    size_t best = 0;
    int64_t most = -1;
    for (size_t i = 0; i < kWays.size(); ++i) {
      int64_t along =
          std::abs(int64_t{kWays[i][0]} * down - int64_t{kWays[i][1]} * across);
      if (i == 2 || along <= most) continue;
      most = along;
      best = i;
    }
    ways[best] += std::abs(across) + std::abs(down);
  };
  size_t x = (column_ * 4 + column) * 4;
  size_t y = (row_ * 4 + row) * 4;
  // The nearer side counts twice, and both if they are as near. The last
  // column of a picture has nothing to its right.
  size_t width = frame().planes[0].width;
  if (history_.above() != nullptr && x > 0) {
    for (int i = 0; i < (row <= column ? 2 : 1); ++i) {
      for (size_t k = 0; k < size && x + k + 1 < width; ++k) {
        add(x + k, row_ * 16 - 2);
      }
    }
  }
  if (history_.left() != nullptr && y > 0) {
    for (int i = 0; i < (column <= row ? 2 : 1); ++i) {
      for (size_t k = 0; k < size && row * 4 + k < 15; ++k) {
        add(column_ * 16 - 2, y + k);
      }
    }
  }
  int64_t all = 0;
  size_t best = 9;
  size_t second = 9;
  for (size_t i = 0; i < ways.size(); ++i) {
    all += ways[i];
    if (best == 9 || ways[i] > ways[best]) {
      second = best;
      best = i;
    } else if (second == 9 || ways[i] > ways[second]) {
      second = i;
    }
  }
  if (all == 0) {
    best = 9;
    second = 9;
  }
  int64_t share = all == 0 ? 0 : ways[best] * 4 / all;
  int32_t mode = decoder_.ForeseeMode(place);
  // At most 32 places with 8 times the largest sample each.
  Float strength = Whole<Float>(all / 4) / Step(0) *
                   Float(size == 8 ? 1.0F / 32 : 1.0F / 16);
  return {All(best, mode, share),
          All(best, second, mode, RoughSize(strength) / 3, size)};
}

// How far the prediction misses beside this quarter.
template <class Float>
std::array<uint32_t, 3> H264Foresight<Float>::OfLuma(const H264Place &place,
                                                     uint32_t near) {
  if (place.now->is_intra()) return {};
  SetPlace(place);
  size_t quarter = place.block;
  decoder_.ForeseeWhole();
  if (quarter == 0) MissOfQuarters();
  Float step = Step(0);
  Float miss =
      (SizeOf(misses_above_[quarter]) + SizeOf(misses_left_[quarter])) / step;
  size_t column = column_ * 4 + quarter % 2 * 2;
  size_t row = row_ * 4 + quarter / 2 * 2;
  int32_t texture = Texture(8, [&](size_t x, size_t y) {
    return Sample(0, column * 4 + x, row * 4 + y);
  });
  int32_t between = 0;
  for (size_t i = 0; i < 4; ++i) {
    size_t x = column + i % 2;
    size_t y = row + i / 2;
    H264Decoder::Parts parts;
    decoder_.Predict(MotionAt(frame(), x, y), 0, static_cast<int32_t>(x * 4),
                     static_cast<int32_t>(y * 4), 4, 4, parts);
    for (size_t k = 0; k < 16; ++k) {
      size_t at = k / 4 * 16 + k % 4;
      between += std::abs(parts.lists[0][at] - parts.lists[1][at]);
    }
  }
  Float apart = Whole<Float>(between) / step;
  int32_t detail = (texture * 3 - decoder_.quantizer() * 2) / 3;
  int32_t rough = RoughSize(miss * Float(1.0F / 16));
  head_inputs_[7] = TameOfOne(miss * Float(0.25F)) * Float(0.6F);
  head_inputs_[8] = Whole<Float>(texture) * Float(1.0F / 12);
  head_inputs_[9] = TameOfOne(apart * Float(1.0F / 16));
  return {All(rough, near),
          All(detail, RoughSize(apart * Float(1.0F / 64)), near),
          All(rough, detail / 2, place.now->luma, quarter)};
}

template <class Float>
std::array<uint32_t, 3> H264Foresight<Float>::OfQuantizer(
    const H264Place &place, uint32_t after) {
  SetPlace(place);
  decoder_.ForeseeWhole();
  int32_t quantizer = decoder_.quantizer();
  int32_t texture = 40;
  if (place.now->type != kH264Intra) {
    texture = Texture(16, [&](size_t x, size_t y) {
      return Sample(0, column_ * 16 + x, row_ * 16 + y);
    });
  }
  auto from = [&](const H264Seen *seen) {
    return Whole<Float>(seen == nullptr ? 0 : seen->quantizer - quantizer);
  };
  int32_t changed = quantizer - slice_.header.quantizer;
  change_inputs_ = {Float(1.0F),
                    Whole<Float>(texture) * Float(1.0F / 8),
                    from(history_.left()),
                    from(history_.above()),
                    from(history_.earlier()),
                    Whole<Float>(changed)};
  Float expected = Limited(change_.Foresee(change_inputs_), 200.0F);
  int32_t nearest = Nearest(expected);
  return {All(Nearest(expected * Float(2.0F))), All(nearest, after),
          All(texture, changed)};
}

template <class Float>
void H264Foresight<Float>::LearnQuantizer(int32_t change) {
  change_.Learn(change_inputs_, Whole<Float>(change), Float(0.9995F));
}

// ---- Coefficients

template <class Float>
typename H264Foresight<Float>::Like H264Foresight<Float>::LikeOf(
    const H264Seen *seen, H264Block kind, size_t plane, size_t block) const {
  Like like;
  if (seen == nullptr) return like;
  bool is_8x8 = kind == H264Block::kLuma8x8;
  if (plane == 0 && seen != &history_.now() &&
      (seen->macroblock.type == kH264Samples ||
       seen->macroblock.has_8x8 != is_8x8)) {
    return like;
  }
  like.is_there = true;
  auto fill = [&](const auto &levels, const auto &signs, size_t first,
                  size_t count) {
    for (size_t i = 0; i < count; ++i) {
      auto level = static_cast<int16_t>(levels[first + i]);
      like.values[i] = signs[first + i] ? static_cast<int16_t>(-level) : level;
    }
  };
  if (kind == H264Block::kChromaDc) {
    fill(seen->chroma_dc[plane - 1], seen->chroma_dc_signs[plane - 1], 0, 4);
  } else if (plane == 0) {
    fill(seen->luma, seen->luma_signs, block * 16, is_8x8 ? 64 : 16);
  } else {
    fill(seen->chroma[plane - 1], seen->chroma_signs[plane - 1], block * 16,
         16);
  }
  return like;
}

// To the left, above, and in the picture before.
template <class Float>
void H264Foresight<Float>::FindLikes(const H264Place &place, H264Block kind) {
  const H264Seen *now = &history_.now();
  const H264Seen *left = history_.left();
  const H264Seen *above = history_.above();
  size_t block = place.block;
  auto of = [&](const H264Seen *seen, size_t at) {
    return LikeOf(seen, kind, plane_, at);
  };
  if (kind == H264Block::kChromaDc) {
    likes_[0] = of(left, 0);
    likes_[1] = of(above, 0);
  } else if (plane_ != 0) {
    likes_[0] = block % 2 == 1 ? of(now, block - 1) : of(left, block + 1);
    likes_[1] = block >= 2 ? of(now, block - 2) : of(above, block + 2);
  } else {
    size_t step = kind == H264Block::kLuma8x8 ? 2 : 1;
    size_t column = kH264Columns[block];
    size_t row = kH264Rows[block];
    likes_[0] = column > 0 ? of(now, kH264Blocks[row * 4 + column - step])
                           : of(left, kH264Blocks[row * 4 + 4 - step]);
    likes_[1] = row > 0 ? of(now, kH264Blocks[(row - step) * 4 + column])
                        : of(above, kH264Blocks[(4 - step) * 4 + column]);
  }
  likes_[2] = of(history_.earlier(), block);
}

template <class Float>
void H264Foresight<Float>::SetView(size_t view, const Values &samples) {
  Values &to = views_[view];
  Float scale = Float(1.0F) / Step(plane_);
  if (side_ == 2) {
    // Of chroma's DC: the transform of the sums of its four blocks.
    std::array<Float, 4> sums;
    for (size_t i = 0; i < 64; ++i) {
      size_t at = i / 32 * 2 + i % 8 / 4;
      sums[at] = sums[at] + samples[i];
    }
    scale = scale * Float(1.0F / 8);
    Float top = sums[0] + sums[1];
    Float bottom = sums[2] + sums[3];
    Float top_across = sums[0] - sums[1];
    Float bottom_across = sums[2] - sums[3];
    to[0] = (top + bottom) * scale;
    to[1] = (top_across + bottom_across) * scale;
    to[2] = (top - bottom) * scale;
    to[3] = (top_across - bottom_across) * scale;
    return;
  }
  std::array<Row, 8> columns;
  for (size_t x = 0; x < side_; ++x) {
    Row column = {};
    for (size_t y = 0; y < side_; ++y) column[y] = samples[y * side_ + x];
    TransformRow(column, side_, columns[x]);
  }
  for (size_t wave = 0; wave < side_; ++wave) {
    Row row = {};
    for (size_t x = 0; x < side_; ++x) row[x] = columns[x][wave];
    Row result;
    TransformRow(row, side_, result);
    for (size_t x = 0; x < side_; ++x) to[wave * side_ + x] = result[x] * scale;
  }
}

// What is missed beside the block goes on into it: along the edge it has the
// waves of the edge, and across it none.
template <class Float>
void H264Foresight<Float>::SetEdges(const Row &above, const Row &left) {
  Float scale = Float(1.0F) / Step(plane_);
  Float mean;
  size_t samples = side_ == 2 ? 8 : side_;
  for (size_t i = 0; i < samples; ++i) mean = mean + Size(above[i]);
  for (size_t i = 0; i < samples; ++i) mean = mean + Size(left[i]);
  edges_ = mean / Whole<Float>(static_cast<int64_t>(samples)) * scale;
  if (side_ == 2) {
    auto halves = [&](const Row &row) {
      Float first = row[0] + row[1] + row[2] + row[3];
      Float second = row[4] + row[5] + row[6] + row[7];
      return std::pair((first + second) * scale, (first - second) * scale);
    };
    auto [sum_above, change_above] = halves(above);
    auto [sum_left, change_left] = halves(left);
    views_[kEdgeAbove][0] = sum_above;
    views_[kEdgeAbove][1] = change_above;
    views_[kEdgeLeft][0] = sum_left;
    views_[kEdgeLeft][2] = change_left;
    return;
  }
  TransformRow(above, side_, edge_above_);
  TransformRow(left, side_, edge_left_);
  for (size_t i = 0; i < side_; ++i) {
    edge_above_[i] = edge_above_[i] * scale;
    edge_left_[i] = edge_left_[i] * scale;
  }
  Float across(side_ == 4 ? 2.0F : 2.82842712F);
  for (size_t y = 0; y < side_; ++y) {
    for (size_t x = 0; x < side_; ++x) {
      views_[kEdgeAbove][y * side_ + x] = edge_above_[x] * across;
      views_[kEdgeLeft][y * side_ + x] = edge_left_[y] * across;
    }
  }
}

template <class Float>
void H264Foresight<Float>::ViewLuma(const H264Place &place) {
  const H264Macroblock &now = *place.now;
  const H264Frame &here = frame();
  size_t column = kH264Columns[place.block];
  size_t row = kH264Rows[place.block];
  size_t across = column_ * 4 + column;
  size_t down = row_ * 4 + row;
  size_t x = across * 4;
  size_t y = down * 4;
  auto left_edge = static_cast<int32_t>(x);
  auto top_edge = static_cast<int32_t>(y);
  auto size = static_cast<uint32_t>(side_);
  std::array<int32_t, 64> predicted;
  Values values;
  for (size_t i = 0; i < side_ * side_; ++i) {
    predicted[i] = Sample(0, x + i % side_, y + i / side_);
    luma_[(row * 4 + i / side_) * 16 + column * 4 + i % side_] =
        static_cast<uint16_t>(predicted[i]);
    values[i] = Whole<Float>(predicted[i]);
  }
  has_luma_ |= (side_ == 8 ? 15U : 1U) << place.block;
  SetView(kPredicted, values);
  views_[kPredicted][0] = Float(0.0F);
  // What another prediction would change.
  auto compare = [&](size_t view, const H264Decoder::Samples16 &other) {
    for (size_t i = 0; i < side_ * side_; ++i) {
      values[i] =
          Whole<Float>(other[i / side_ * 16 + i % side_] - predicted[i]);
    }
    SetView(view, values);
  };

  Row above = {};
  Row left = {};
  if (now.is_intra()) {
    bool has_above = row > 0 || history_.above() != nullptr;
    bool has_left = column > 0 || history_.left() != nullptr;
    // Both edges, each the more the nearer it is.
    if (has_above || has_left) {
      for (size_t i = 0; i < side_ * side_; ++i) {
        Float weight_above;
        Float weight_left;
        Float sum;
        if (has_above) {
          weight_above =
              Float(1.0F) / Whole<Float>(static_cast<int64_t>(i / side_ + 1));
          sum = Whole<Float>(Sample(0, x + i % side_, y - 1)) * weight_above;
        }
        if (has_left) {
          weight_left =
              Float(1.0F) / Whole<Float>(static_cast<int64_t>(i % side_ + 1));
          sum =
              sum + Whole<Float>(Sample(0, x - 1, y + i / side_)) * weight_left;
        }
        values[i] =
            sum / (weight_above + weight_left) - Whole<Float>(predicted[i]);
      }
      SetView(kBetweenLists, values);
    }
    if (slice_.header.type != H264SliceType::kI) {
      // The same place in the reference, moved like what is beside it.
      const std::vector<H264Reference> &references = decoder_.references(0);
      const H264Frame *from = references[0].frame.get();
      H264Vector vector;
      auto take = [&](const H264Place &, const H264Seen *seen, size_t at_x,
                      size_t at_y) {
        if (seen == nullptr || seen->macroblock.is_intra()) return false;
        const H264Motion &motion = MotionAt(here, at_x, at_y);
        if (motion.references[0] < 0) return false;
        vector = motion.vectors[0];
        from =
            references[static_cast<size_t>(motion.references[0])].frame.get();
        return true;
      };
      if (!take(place, history_.left(), column_ * 4 - 1, row_ * 4)) {
        take(place, history_.above(), column_ * 4, row_ * 4 - 1);
      }
      H264Decoder::Samples16 other;
      SampleH264Luma(
          from->planes[0], left_edge * 4 + vector.x, top_edge * 4 + vector.y,
          slice_.sequence.luma_bits,
          {.samples = other, .stride = 16, .width = size, .height = size});
      compare(kByLeft, other);
    }
    // The slope before the edge, carried on over it.
    for (size_t i = 0; i < side_; ++i) {
      if (has_above) {
        above[i] = Whole<Float>(2 * Sample(0, x + i, y - 1) -
                                Sample(0, x + i, y - 2) - predicted[i]);
      }
      if (has_left) {
        left[i] = Whole<Float>(2 * Sample(0, x - 1, y + i) -
                               Sample(0, x - 2, y + i) - predicted[i * side_]);
      }
    }
    SetEdges(above, left);
    return;
  }

  // What each list alone predicts. The 4x4 blocks of one may differ.
  H264Decoder::Parts parts;
  for (size_t i = 0; i < side_ * side_ / 16; ++i) {
    size_t part_x = i % 2 * 4;
    size_t part_y = i / 2 * 4;
    decoder_.Predict(MotionAt(here, across + i % 2, down + i / 2), 0,
                     left_edge + static_cast<int32_t>(part_x),
                     top_edge + static_cast<int32_t>(part_y), 4, 4, parts);
    for (size_t k = 0; k < 16; ++k) {
      size_t at = k / 4 * 16 + k % 4;
      values[(part_y + k / 4) * side_ + part_x + k % 4] =
          Whole<Float>(parts.lists[0][at] - parts.lists[1][at]);
    }
  }
  SetView(kBetweenLists, values);
  auto by_motion_of = [&](size_t view, const H264Seen *seen, size_t at_x,
                          size_t at_y) {
    if (seen == nullptr || seen->macroblock.is_intra()) return;
    decoder_.Predict(MotionAt(here, at_x, at_y), 0, left_edge, top_edge, size,
                     size, parts);
    compare(view, parts.both);
  };
  by_motion_of(kByLeft, history_.left(), column_ * 4 - 1, down);
  by_motion_of(kByAbove, history_.above(), across, row_ * 4 - 1);
  by_motion_of(kByCorner, history_.At(1, -1), column_ * 4 + 4, row_ * 4 - 1);

  // The motion carried on to the nearest pictures that it does not use.
  const H264Motion &motion = MotionAt(here, across, down);
  size_t list = motion.references[0] >= 0 ? 0 : 1;
  int64_t apart = int64_t{motion.orders[list]} - here.order;
  if (apart != 0) {
    std::vector<std::shared_ptr<const H264Frame>> frames = decoder_.kept();
    std::erase_if(frames, [&](const std::shared_ptr<const H264Frame> &one) {
      return (motion.references[0] >= 0 && one->number == motion.pictures[0]) ||
             (motion.references[1] >= 0 && one->number == motion.pictures[1]) ||
             one->planes[0].samples.size() != here.planes[0].samples.size();
    });
    std::ranges::stable_sort(
        frames, {}, [&](const std::shared_ptr<const H264Frame> &one) {
          return std::abs(int64_t{one->order} - here.order);
        });
    for (size_t i = 0; i < std::min<size_t>(frames.size(), 2); ++i) {
      int64_t distance = int64_t{frames[i]->order} - here.order;
      auto carried = [&](int16_t value) {
        return static_cast<int32_t>(std::clamp<int64_t>(
            DivideRounded(value * distance, apart), -2'000, 2'000));
      };
      H264Decoder::Samples16 other;
      SampleH264Luma(
          frames[i]->planes[0], left_edge * 4 + carried(motion.vectors[list].x),
          top_edge * 4 + carried(motion.vectors[list].y),
          slice_.sequence.luma_bits,
          {.samples = other, .stride = 16, .width = size, .height = size});
      compare(kFar + i, other);
    }
  }

  MissAround(column, row, size, 2, false, above, left);
  Float scale = Float(1.0F) / Step(0);
  TransformRow(above, side_, next_above_);
  TransformRow(left, side_, next_left_);
  for (size_t i = 0; i < side_; ++i) {
    next_above_[i] = next_above_[i] * scale;
    next_left_[i] = next_left_[i] * scale;
  }
  MissAround(column, row, size, 1, false, above, left);
  SetEdges(above, left);
}

template <class Float>
void H264Foresight<Float>::ViewChroma(const H264Place &place, H264Block kind) {
  const H264Macroblock &now = *place.now;
  const H264Frame &here = frame();
  bool is_dc = kind == H264Block::kChromaDc;
  size_t size = is_dc ? 8 : 4;
  size_t column = is_dc ? 0 : place.block % 2;
  size_t row = is_dc ? 0 : place.block / 2;
  size_t x = column_ * 8 + column * 4;
  size_t y = row_ * 8 + row * 4;
  auto left_edge = static_cast<int32_t>(x);
  auto top_edge = static_cast<int32_t>(y);
  auto samples = static_cast<uint32_t>(size);
  auto predicted = [&](size_t at_x, size_t at_y) {
    return Sample(plane_, x + at_x, y + at_y);
  };
  Values values = {};
  auto view = [&](size_t which, auto at) {
    for (size_t i = 0; i < size * size; ++i) values[i] = at(i % size, i / size);
    SetView(which, values);
  };
  view(kPredicted, [&](size_t at_x, size_t at_y) {
    return Whole<Float>(predicted(at_x, at_y));
  });
  views_[kPredicted][0] = Float(0.0F);

  bool has_above = row > 0 || history_.above() != nullptr;
  bool has_left = column > 0 || history_.left() != nullptr;
  Row above = {};
  Row left = {};
  // In 4x4 blocks of luma.
  size_t across = column_ * 4 + column * 2;
  size_t down = row_ * 4 + row * 2;
  if (now.is_intra()) {
    for (size_t i = 0; i < size; ++i) {
      if (has_above) {
        above[i] = Whole<Float>(Sample(plane_, x + i, y - 1) - predicted(i, 0));
      }
      if (has_left) {
        left[i] = Whole<Float>(Sample(plane_, x - 1, y + i) - predicted(0, i));
      }
    }
  } else {
    H264Decoder::Parts parts;
    if (!is_dc) {
      decoder_.Predict(MotionAt(here, across, down), plane_, left_edge,
                       top_edge, 4, 4, parts);
      view(kBetweenLists, [&](size_t at_x, size_t at_y) {
        size_t at = at_y * 16 + at_x;
        return Whole<Float>(parts.lists[0][at] - parts.lists[1][at]);
      });
    }
    auto by_motion_of = [&](size_t which, const H264Seen *seen, size_t at_x,
                            size_t at_y) {
      if (seen == nullptr || seen->macroblock.is_intra()) return;
      decoder_.Predict(MotionAt(here, at_x, at_y), plane_, left_edge, top_edge,
                       samples, samples, parts);
      view(which, [&](size_t i, size_t j) {
        return Whole<Float>(parts.both[j * 16 + i] - predicted(i, j));
      });
    };
    by_motion_of(kByLeft, history_.left(), column_ * 4 - 1, down);
    by_motion_of(kByAbove, history_.above(), across, row_ * 4 - 1);
    for (size_t part = 0; part < size; part += 4) {
      auto offset = static_cast<int32_t>(part);
      if (has_above) {
        decoder_.Predict(MotionAt(here, across + part / 2, down), plane_,
                         left_edge + offset, top_edge - 1, 4, 1, parts);
        for (size_t i = 0; i < 4; ++i) {
          above[part + i] =
              Whole<Float>(Sample(plane_, x + part + i, y - 1) - parts.both[i]);
        }
      }
      if (has_left) {
        decoder_.Predict(MotionAt(here, across, down + part / 2), plane_,
                         left_edge - 1, top_edge + offset, 1, 4, parts);
        for (size_t i = 0; i < 4; ++i) {
          left[part + i] = Whole<Float>(Sample(plane_, x - 1, y + part + i) -
                                        parts.both[i * 16]);
        }
      }
    }
  }

  // What luma missed here.
  view(kByCorner, [&](size_t at_x, size_t at_y) {
    int32_t sum = 0;
    for (size_t i = 0; i < 4; ++i) {
      size_t luma_x = (x % 8 + at_x) * 2 + i % 2;
      size_t luma_y = (y % 8 + at_y) * 2 + i / 2;
      size_t block = kH264Blocks[luma_y / 4 * 4 + luma_x / 4];
      if ((has_luma_ >> block & 1) == 0) continue;
      sum += Sample(0, column_ * 16 + luma_x, row_ * 16 + luma_y) -
             luma_[luma_y * 16 + luma_x];
    }
    return Whole<Float>(sum) * Float(0.25F);
  });
  if (plane_ == 2) {
    Like first = LikeOf(&history_.now(), kind, 1, place.block);
    for (size_t i = 0; i < side_ * side_; ++i) {
      views_[kFar][PlaceOf(i)] = Whole<Float>(first.values[i]);
    }
  }
  if (!is_dc) {
    // The block's mean is known already. Its edges miss that much less.
    static constexpr std::array<std::array<int32_t, 4>, 4> kSigns = {
        {{1, 1, 1, 1}, {1, -1, 1, -1}, {1, 1, -1, -1}, {1, -1, -1, 1}}};
    Like dc = LikeOf(&history_.now(), H264Block::kChromaDc, plane_, 0);
    int32_t sum = 0;
    for (size_t i = 0; i < 4; ++i) sum += kSigns[place.block][i] * dc.values[i];
    // The transform of the four has a length of 2, and that of the block of 4.
    Float mean = Whole<Float>(sum) * Step(plane_) * Float(1.0F / 8);
    for (size_t i = 0; i < size; ++i) {
      if (has_above) above[i] = above[i] - mean;
      if (has_left) left[i] = left[i] - mean;
    }
  }
  SetEdges(above, left);
}

template <class Float>
bool H264Foresight<Float>::BeginBlock(const H264Place &place, H264Block kind) {
  SetPlace(place);
  has_block_ = false;
  decoder_.Foresee(place, kind);
  if (kind == H264Block::kLumaDc) {
    for (size_t i = 0; i < 256; ++i) {
      luma_[i] = static_cast<uint16_t>(
          Sample(0, column_ * 16 + i % 16, row_ * 16 + i / 16));
    }
    has_luma_ = 0xFFFF;
    return false;
  }
  plane_ = place.plane;
  // Chroma of 4:2:2 is rare.
  if (plane_ != 0 && slice_.sequence.chroma != 1) return false;
  has_block_ = true;
  block_kind_ = kind;
  static constexpr std::array<size_t, 6> kKinds = {0, 2, 0, 4, 3, 1};
  kind_ = kKinds[static_cast<size_t>(kind)];
  side_ = kind == H264Block::kLuma8x8    ? 8
          : kind == H264Block::kChromaDc ? 2
                                         : 4;
  first_ = kind == H264Block::kLumaAc || kind == H264Block::kChromaAc ? 1 : 0;
  const H264Motion &motion = MotionAt(frame(), column_ * 4, row_ * 4);
  bool has_both = motion.references[0] >= 0 && motion.references[1] >= 0;
  macroblock_kind_ = place.now->is_intra() ? 0 : has_both ? 1 : 2;
  views_ = {};
  edge_above_ = {};
  edge_left_ = {};
  next_above_ = {};
  next_left_ = {};
  told_above_ = {};
  told_left_ = {};
  FindLikes(place, kind);
  if (plane_ == 0) {
    ViewLuma(place);
  } else {
    ViewChroma(place, kind);
  }

  // How much is to be expected of all of it, if its last is in the middle.
  Known known;
  known.last = static_cast<int32_t>(side_ * side_ / 2);
  Float sum;
  for (size_t i = first_; i < side_ * side_; ++i) {
    at_ = i;
    size_inputs_ = SizeInputs(i, 0, 0);
    size_inputs_[13] =
        Whole<Float>(known.last - static_cast<int32_t>(i)) * Float(0.125F);
    Float size =
        sizes_[(kind_ * 3 + macroblock_kind_) * 64 + i].Foresee(size_inputs_);
    sum = sum + Clamped(size, Float(0.0F), Float(1'000.0F));
  }
  expected_block_ = std::min(
      Floor(LogarithmOfTwo(sum * Float(8.0F) + Float(1.0F)) * Float(2.0F)), 25);
  return true;
}

// Where a coefficient stands, in rows.
template <class Float>
size_t H264Foresight<Float>::PlaceOf(size_t at) const {
  return side_ == 2 ? at : side_ == 4 ? kH264Zigzag4x4[at] : kH264Zigzag8x8[at];
}

template <class Float>
auto H264Foresight<Float>::SignInputs(size_t at) const
    -> std::array<Float, kSignInputs> {
  std::array<Float, kSignInputs> inputs = {};
  size_t place = PlaceOf(at);
  size_t x = place % side_;
  size_t y = place / side_;
  for (size_t i = 0; i < kViews; ++i) {
    inputs[i] = Limited(views_[i][place], 30.0F);
  }
  for (size_t i = 0; i < 2; ++i) {
    inputs[9 + i] =
        Whole<Float>(std::clamp<int32_t>(likes_[i].values[at], -9, 9));
  }
  if (side_ == 2) {
    if (y == 0) inputs[11] = Limited(views_[kEdgeAbove][place], 30.0F);
    if (x == 0) inputs[12] = Limited(views_[kEdgeLeft][place], 30.0F);
    return inputs;
  }
  // The edges less what is told of them, along the coefficient's own waves,
  // and along the others.
  const Bases<Float> &bases = BasesOf<Float>(side_);
  Float two(2.0F);
  auto above = [&](size_t i) { return edge_above_[i] - told_above_[i]; };
  auto left = [&](size_t i) { return edge_left_[i] - told_left_[i]; };
  inputs[11] = Limited(above(x) * bases[y][0] * two, 30.0F);
  inputs[12] = Limited(left(y) * bases[x][0] * two, 30.0F);
  for (size_t i = 0; i < std::min<size_t>(side_, 6); ++i) {
    if (i != x) inputs[13 + i] = Limited(above(i), 20.0F);
    if (i != y) inputs[19 + i] = Limited(left(i), 20.0F);
  }
  inputs[25] = Limited(next_above_[x], 30.0F);
  inputs[26] = Limited(next_left_[y], 30.0F);
  return inputs;
}

template <class Float>
auto H264Foresight<Float>::SizeInputs(size_t at, int32_t next,
                                      int32_t beyond) const
    -> std::array<Float, kSizeInputs> {
  size_t place = PlaceOf(at);
  auto root = [&](size_t view) {
    return SquareRoot(Limited(Size(views_[view][place]), 1'000.0F));
  };
  auto like = [&](size_t i) {
    return Whole<Float>(
        std::min<int32_t>(std::abs(int32_t{likes_[i].values[at]}), 20));
  };
  size_t set = (kind_ * 3 + macroblock_kind_) * 64 + at;
  Float expected = Limited(signs_[set].Foresee(SignInputs(at)), 1'000.0F);
  return {Float(1.0F),
          root(kPredicted),
          root(kBetweenLists),
          root(kByLeft),
          root(kEdgeAbove),
          root(kEdgeLeft),
          like(0),
          like(1),
          like(2),
          Whole<Float>(next),
          Whole<Float>(beyond),
          Size(expected),
          SquareRoot(Limited(edges_, 1'000.0F)),
          Float(0.0F),
          root(kFar),
          root(kFarther),
          root(kByAbove)};
}

template <class Float>
typename H264Foresight<Float>::Level H264Foresight<Float>::OfLevel(
    size_t at, const Known &known, int32_t next, int32_t beyond) {
  at_ = at + first_;
  spot_ = at_;
  size_t place = PlaceOf(at_);
  size_t x = place % side_;
  size_t y = place / side_;
  size_inputs_ = SizeInputs(at_, next, beyond);
  int32_t to_last = known.last - static_cast<int32_t>(at);
  size_inputs_[13] =
      Whole<Float>(known.last - static_cast<int32_t>(at_)) * Float(0.125F);
  size_t set = (kind_ * 3 + macroblock_kind_) * 64 + at_;
  expected_ =
      Clamped(sizes_[set].Foresee(size_inputs_), Float(0.0F), Float(1'000.0F));
  int32_t fine =
      std::min(Floor(LogarithmOfTwo(expected_ * Float(40.0F) + Float(1.0F)) *
                     Float(4.0F)),
               40);

  // For the network.
  level_inputs_ = {};
  size_t count = 0;
  auto add = [&](Float value) { level_inputs_[count++] = value; };
  auto add_if = [&](bool value) { add(Float(value ? 1.0F : 0.0F)); };
  auto tame = [](int32_t value) { return Tame(Whole<Float>(value)); };
  for (const Values &view : views_) add(Tame(view[place]));
  size_t size = side_ * side_;
  for (const Like &like : likes_) {
    auto of = [&](size_t i) {
      return like.is_there && i < size ? tame(like.values[i]) : Float(0.0F);
    };
    add(of(at_));
    add(at_ == 0 ? Float(0.0F) : of(at_ - 1));
    add(of(at_ + 1));
    add_if(!like.is_there);
  }
  static constexpr std::array<std::array<size_t, 2>, 9> kBeyond = {
      {{1, 0}, {0, 1}, {1, 1}, {2, 0}, {0, 2}, {2, 1}, {1, 2}, {3, 0}, {0, 3}}};
  // Chroma's DC has no places there.
  size_t known_x = side_ == 2 ? 0 : x;
  size_t known_y = side_ == 2 ? 0 : y;
  for (const std::array<size_t, 2> &beside : kBeyond) {
    add(tame(known.levels[std::min<size_t>(known_y + beside[1], 9)]
                         [std::min<size_t>(known_x + beside[0], 9)]));
  }
  add(Whole<Float>(known.count) * Float(0.125F));
  add(known.count == 0
          ? Float(0.0F)
          : Tame(Whole<Float>(known.sum) / Whole<Float>(known.count)));
  add(Whole<Float>(known.large) * Float(0.25F));
  add(Whole<Float>(to_last) * Float(1.0F / 16));
  add_if(to_last < 3);
  add(Whole<Float>(decoder_.quantizer() - 20) * Float(1.0F / 15));
  add(Tame(expected_));
  add(Tame(size_inputs_[11]));
  add(Tame(edges_));
  add(Whole<Float>(expected_block_) * Float(1.0F / 12));
  add_if(macroblock_kind_ == 0);
  add_if(macroblock_kind_ == 1);
  add_if(slice_.header.type == H264SliceType::kB);
  add_if(slice_.header.type == H264SliceType::kI);
  add_if(plane_ == 2);
  add(Whole<Float>(std::popcount(now_->has_ac[0])) * Float(1.0F / 16));
  uint8_t type = now_->type;
  add_if(type == 0);
  add_if(type == 3 || type == 22);
  std::array<Float, kSignInputs> signs = SignInputs(at_);
  add(Tame(signs[11]));
  add(Tame(signs[12]));
  add(Whole<Float>(static_cast<int64_t>(x)) * Float(0.25F));
  add(Whole<Float>(static_cast<int64_t>(y)) * Float(0.25F));
  return {.coarse = fine / 3, .fine = fine};
}

template <class Float>
int32_t H264Foresight<Float>::OfSign() {
  size_t set = (kind_ * 3 + macroblock_kind_) * 64 + at_;
  Float expected = Limited(signs_[set].Foresee(SignInputs(at_)), 1'000.0F);
  int32_t size = RoughSize(expected);
  return expected < Float(0.0F) ? -size : size;
}

template <class Float>
Float H264Foresight<Float>::OfSignBit(int32_t magnitude) {
  std::array<Float, kNetworkInputs> inputs = {};
  size_t count = 0;
  auto add = [&](Float value) { inputs[count++] = value; };
  std::array<Float, kSignInputs> signs = SignInputs(at_);
  Float size = Whole<Float>(std::min(magnitude, 6));
  size_t set = (kind_ * 3 + macroblock_kind_) * 64 + at_;
  for (size_t i = 0; i < 13; ++i) {
    add(Squashed(signs[i]));
    add(Limited(signs[i] * size, 4.0F) * Float(0.5F));
  }
  Float expected = Limited(signs_[set].Foresee(signs), 1'000.0F);
  add(Squashed(expected));
  add(Limited(expected * size, 4.0F));
  add(Limited(expected, 3.0F));
  for (size_t i = 13; i < kSignInputs; ++i) {
    add(Limited(signs[i], 3.0F) * Float(0.5F));
  }
  Float late = Limited(late_signs_[set].Foresee(signs), 1'000.0F);
  add(Limited(late * size, 4.0F));
  return sign_networks_[kind_].Foresee(std::span(inputs).first(count), spot_,
                                       0);
}

template <class Float>
void H264Foresight<Float>::Learn(int32_t value) {
  size_t set = (kind_ * 3 + macroblock_kind_) * 64 + at_;
  Float number = Whole<Float>(std::clamp(value, -30, 30));
  if (value != 0) {
    std::array<Float, kSignInputs> inputs = SignInputs(at_);
    signs_[set].Learn(inputs, number, Float(0.9999F));
    late_signs_[set].Learn(inputs, number, Float(0.997F));
    const Bases<Float> &bases = BasesOf<Float>(side_);
    size_t place = PlaceOf(at_);
    size_t x = place % side_;
    size_t y = place / side_;
    Float whole = Whole<Float>(std::clamp(value, -100'000, 100'000));
    told_above_[x] = told_above_[x] + whole * bases[y][0];
    told_left_[y] = told_left_[y] + whole * bases[x][0];
  }
  sizes_[set].Learn(size_inputs_, Size(number), Float(0.9998F));
}

template class H264Foresight<ExactFloat>;
template class H264Foresight<SoftFloat>;

}  // namespace refold
