// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_fast_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/fast_step.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_measures.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/level_size.h"

namespace refold {
namespace {

using h264_measures::All;
using h264_measures::kScan4x4;
using h264_measures::kScan8x8;
using h264_measures::Magnitude;
using h264_measures::Rough;
using h264_measures::RoughWithSign;
using h264_measures::Spot;

// Kinds of bits.
enum Kind : uint32_t {
  kSkipped,
  kTransform8x8,
  kIsOther,
  kOtherType,
  kRareType,
  kQuarterType,
  kReference,
  kMotionSize,
  kMotionSign = kMotionSize + 2,
  kIsOtherMode = kMotionSign + 2,
  kOtherMode,
  kChromaMode,
  kHasLuma,
  kHasChroma,
  kQuantizer,
  // Of each H264Block.
  kHasAny,
  kLast = kHasAny + 6,
  kOnlyFirst = kLast + 6,
  kEndOfKinds,
};

constexpr uint32_t kBlocks = 6;
// Of a block: which kind, and whether the macroblock is intra.
constexpr uint32_t kBlockKinds = kBlocks * 2;

// The steps of a size that are foreseen. More are rare.
constexpr uint32_t kModelledSteps = 15;

// Larger coefficients count as much as this.
constexpr uint32_t kMostSize = 20;

// How large the coefficients are around one, in 16 steps.
constexpr uint32_t kMostNear = 63;
constexpr auto kNearSteps = [] {
  std::array<uint8_t, kMostNear + 1> steps = {};
  for (uint32_t i = 0; i < steps.size(); ++i) {
    steps[i] = static_cast<uint8_t>(i < 8    ? i
                                    : i < 12 ? 8
                                    : i < 16 ? 9
                                    : i < 24 ? 10
                                    : i < 32 ? 11
                                    : i < 48 ? 12
                                             : 13);
  }
  return steps;
}();
// The same of the blocks beside, in 8 steps.
constexpr auto kBesideSteps = [] {
  std::array<uint8_t, 256> steps = {};
  for (uint32_t i = 0; i < steps.size(); ++i) {
    steps[i] = static_cast<uint8_t>(i < 1    ? 0
                                    : i < 3  ? 1
                                    : i < 5  ? 2
                                    : i < 8  ? 3
                                    : i < 14 ? 4
                                    : i < 26 ? 5
                                    : i < 50 ? 6
                                             : 7);
  }
  return steps;
}();

// The sizes of the blocks to the left and above together, with those next to
// each in scanning order: 4 times the size of one that is alike in all. None
// may be more than 31.
using Sixteen = uint8_t __attribute__((ext_vector_type(16)));
Sixteen Beside(const std::array<uint8_t, 16> &left,
               const std::array<uint8_t, 16> &above) {
  auto both = std::bit_cast<Sixteen>(left) + std::bit_cast<Sixteen>(above);
  Sixteen none = 0;
  Sixteen next = __builtin_shufflevector(both, none, 1, 2, 3, 4, 5, 6, 7, 8, 9,
                                         10, 11, 12, 13, 14, 15, 16);
  Sixteen last = __builtin_shufflevector(both, none, 16, 0, 1, 2, 3, 4, 5, 6, 7,
                                         8, 9, 10, 11, 12, 13, 14);
  return both * uint8_t{2} + next + last;
}

}  // namespace

template <class Coder>
struct H264FastModel<Coder>::Around {
  uint32_t number = 0;
  // The kind of block and of macroblock.
  uint32_t kinds = 0;
  uint32_t block = 0;
  uint32_t plane = 0;
  uint32_t luma = 0;
  uint32_t spots = 0;
  // How many coefficients they have, or -1 if they are not there.
  int32_t left_count = -1;
  int32_t upper_count = -1;
  // About how many are expected, at most 15.
  uint32_t count = 15;
  // Whether there were any in the picture before, and in the first chroma
  // plane.
  uint32_t others = 0;
  // Where this block is kept.
  Kept *left = nullptr;
  Kept *above = nullptr;
  Sixteen beside = 0;
};

template <class Coder>
H264FastModel<Coder>::H264FastModel(Coder &coder, FastContexts<Coder> &rare)
    : coder_(coder),
      rare_(rare),
      motion_bits_(size_t{2} * 17 * 8),
      large_bits_(size_t{kBlockKinds} * 8 * 16 * 4),
      not_zero_({std::vector<FastCell>(size_t{kBlockKinds} * 16 * 16),
                 std::vector<FastCell>(size_t{kBlockKinds} * 8 * 16),
                 std::vector<FastCell>(size_t{kBlockKinds} * 16 * 8 * 8)}),
      not_zero_weights_(size_t{kBlockKinds} * 16),
      sizes_({std::vector<FastCell>(size_t{kBlockKinds} * 16 * 16),
              std::vector<FastCell>(size_t{kBlockKinds} * 8 * 16 * 16),
              std::vector<FastCell>(size_t{kBlockKinds} * 16 * 8 * 16)}),
      size_weights_(size_t{kBlockKinds} * 16) {
  static_assert(kEndOfKinds <= kKinds);
}

template <class Coder>
void H264FastModel<Coder>::Begin(const H264ParameterSets::Slice &slice) {
  const H264Sequence &sequence = slice.sequence;
  size_t end = size_t{sequence.width} * sequence.frame_height();
  ++slice_;
  if (width_ != sequence.width || end_ != end) {
    // Nothing of another size helps.
    width_ = sequence.width;
    end_ = end;
    first_slice_ = slice_;
    // They only grow, and what is in them is too old to be used: a stream may
    // change its size with every slice, and clearing them would take long.
    if (picture_.size() < end) {
      picture_.resize(end);
      before_.resize(end);
    }
    if (upper_edges_.size() < width_) upper_edges_.resize(width_);
  } else if (slice.header.first_macroblock == 0) {
    std::swap(picture_, before_);
  }
  slice_type_ = static_cast<uint32_t>(slice.header.type);
  has_cabac_ = slice.parameters.has_cabac;
  quantizer_ = slice.header.quantizer;
  least_quantizer_ = -6 * static_cast<int32_t>(sequence.luma_bits - 8);
  entered_ = SIZE_MAX;
}

template <class Coder>
void H264FastModel<Coder>::Enter(const H264Place &place) {
  size_t at = place.macroblock;
  if (entered_ == at) return;
  entered_ = at;
  size_t column = at % width_;
  left_ = place.left == nullptr ? nullptr : &picture_[at - 1];
  above_ = place.above == nullptr ? nullptr : &picture_[at - width_];
  right_ = place.above == nullptr || column + 1 == width_
               ? nullptr
               : &picture_[at - width_ + 1];
  earlier_ = before_[at].slice >= first_slice_ ? &before_[at] : nullptr;
  upper_edge_ = &upper_edges_[column];
}

template <class Coder>
bool H264FastModel<Coder>::Skipped(const H264Place &place, uint32_t near,
                                   bool value) {
  Enter(place);
  uint32_t right = TypeOf(right_) == kH264Skipped ? 1 : 0;
  return rare_.Bit(value, kSkipped, near,
                   {All(TypeOf(left_), TypeOf(above_), right, slice_type_),
                    All(TypeOf(earlier_), near, right, slice_type_),
                    All(near, slice_type_)});
}

template <class Coder>
bool H264FastModel<Coder>::EndOfSlice(const H264Place &place, bool value) {
  ++macroblocks_;
  const H264Macroblock &now = *place.now;
  size_t at = place.macroblock;
  picture_[at] = {.slice = slice_,
                  .type = now.type,
                  .has_8x8 = now.has_8x8,
                  .luma = now.luma,
                  .chroma = now.chroma,
                  .quantizer = quantizer_,
                  .has_ac = now.has_ac,
                  .references = now.references};
  uint32_t place_of_end = at + 1 == end_            ? 2
                          : (at + 1) % width_ == 0 ? 1
                                                   : 0;
  return coder_.Bit(value, ends_[place_of_end]);
}

template <class Coder>
uint8_t H264FastModel<Coder>::Padding(uint8_t value) {
  return static_cast<uint8_t>(coder_.Plain(value, 8));
}

template <class Coder>
void H264FastModel<Coder>::Samples(std::span<uint8_t> samples) {
  for (uint8_t &sample : samples) {
    sample = static_cast<uint8_t>(coder_.Plain(sample, 8));
  }
}

template <class Coder>
bool H264FastModel<Coder>::Transform8x8(const H264Place &place, uint32_t near,
                                        bool value) {
  const H264Macroblock &now = *place.now;
  uint32_t before = earlier_ == nullptr ? 2 : earlier_->has_8x8 ? 1 : 0;
  return rare_.Bit(value, kTransform8x8, near,
                   {All(near, now.type, slice_type_),
                    All(now.luma, near, slice_type_), All(before, near)});
}

template <class Coder>
uint8_t H264FastModel<Coder>::Type(const H264Place &place, uint32_t near,
                                   uint8_t value) {
  Enter(place);
  // Those of a slice of type I begin there.
  uint32_t first =
      slice_type_ == static_cast<uint32_t>(H264SliceType::kI) ? kH264Intra : 0;
  Contexts contexts = {All(TypeOf(left_), TypeOf(above_), slice_type_),
                       All(TypeOf(earlier_), near, slice_type_),
                       All(near, slice_type_)};
  uint32_t number = value - first;
  if (!rare_.Bit(number != 0, kIsOther, near, contexts)) {
    return static_cast<uint8_t>(first);
  }
  constexpr uint32_t kCommon = 7;
  number = 1 + rare_.Tree(std::min(number - 1, kCommon), 3, kOtherType, near,
                          contexts);
  if (number > kCommon) {
    number += rare_.Tree(value - first - number, 6, kRareType, 0, contexts);
  }
  return static_cast<uint8_t>(first + number);
}

template <class Coder>
bool H264FastModel<Coder>::OnlyFirst(const H264Place &, bool value) {
  return rare_.Bit(
      value, kOnlyFirst, 0,
      {All(TypeOf(left_), TypeOf(above_)), All(TypeOf(earlier_)), 0});
}

template <class Coder>
uint8_t H264FastModel<Coder>::QuarterType(const H264Place &place,
                                          uint8_t value) {
  uint32_t at = place.block;
  constexpr uint32_t kNone = 20;
  auto of = [&](uint32_t quarter) {
    return at > quarter ? quarters_[quarter] : kNone;
  };
  uint32_t last = at == 0 ? kNone : of(at - 1);
  value = static_cast<uint8_t>(
      rare_.Tree(value, 4, kQuarterType, at,
                 {All(at, of(0), of(1), of(2), slice_type_),
                  All(TypeOf(left_), TypeOf(above_), slice_type_),
                  All(last, slice_type_)}));
  quarters_[at] = value;
  return value;
}

template <class Coder>
uint32_t H264FastModel<Coder>::Reference(const H264Place &place, uint32_t near,
                                         uint32_t value) {
  uint32_t list = place.list;
  uint32_t row = place.row / 2;
  uint32_t column = place.column / 2;
  uint32_t quarter = row * 2 + column;
  auto of = [&](const auto *other, uint32_t at) {
    return other == nullptr ? 40 : other->references[list][at];
  };
  int32_t left = column == 1 ? of(place.now, quarter - 1)
                             : of(place.left, quarter + 1);
  int32_t above =
      row == 1 ? of(place.now, quarter - 2) : of(place.above, quarter + 2);
  return rare_.Unary(value, 32, kReference, near,
                     {All(left, above, list, slice_type_),
                      All(of(earlier_, quarter), list, slice_type_),
                      All(near, list, slice_type_)});
}

template <class Coder>
int32_t H264FastModel<Coder>::Motion(const H264Place &place,
                                     uint32_t coordinate, uint32_t near,
                                     int32_t value) {
  uint32_t list = place.list;
  uint32_t at = place.row * 4 + place.column;
  auto of = [&](const H264Macroblock *other, uint32_t in_list, uint32_t block) {
    if (other == nullptr) return 0;
    return int32_t{other->motion[in_list][block][coordinate]};
  };
  int32_t left = place.column > 0 ? of(place.now, list, at - 1)
                                  : of(place.left, list, at + 3);
  int32_t above = place.row > 0 ? of(place.now, list, at - 4)
                                : of(place.above, list, at + 12);
  int32_t other = of(place.now, 1 - list, at);
  int32_t across = coordinate == 0 ? 0 : horizontal_;
  int32_t sizes =
      Rough(static_cast<int32_t>(Magnitude(left) + Magnitude(above)));
  uint32_t shape = place.columns * 8 + place.rows;
  uint32_t number = coordinate * 4 + slice_type_;

  // How many bits it has, and those.
  uint32_t size = Magnitude(value);
  uint32_t bits = rare_.Unary(
      static_cast<uint32_t>(std::bit_width(size)), 16, kMotionSize + coordinate,
      static_cast<uint32_t>(std::min(sizes, 7)),
      {All(sizes, Rough(across), shape, slice_type_),
       All(sizes, near, slice_type_),
       All(Rough(across), shape, Rough(other), list, slice_type_)});
  if (coordinate == 0) horizontal_ = 0;
  if (bits == 0) return 0;
  uint32_t result = 1;
  uint32_t left_to_go = bits - 1;
  if (left_to_go > 0) {
    --left_to_go;
    SingleCell &cell =
        motion_bits_[(coordinate * 17 + bits) * 8 +
                     static_cast<uint32_t>(std::min(sizes, 7))];
    result = 2 + (coder_.Bit((size >> left_to_go & 1) != 0, cell) ? 1 : 0);
  }
  if (left_to_go > 0) {
    result = result << left_to_go | coder_.Plain(size, left_to_go);
  }
  bool is_negative = rare_.Bit(
      value < 0, kMotionSign + coordinate, 0,
      {All(RoughWithSign(left), RoughWithSign(above), number),
       All(RoughWithSign(across), RoughWithSign(other), list, number),
       All(RoughWithSign(across), number)});
  auto vector = static_cast<int32_t>(result);
  if (is_negative) vector = -vector;
  if (coordinate == 0) horizontal_ = vector;
  return vector;
}

template <class Coder>
int8_t H264FastModel<Coder>::IntraMode(const H264Place &place, int8_t value) {
  uint32_t column = kH264Columns[place.block];
  uint32_t row = kH264Rows[place.block];
  bool is_8x8 = place.now->has_8x8;
  auto of = [](const H264Macroblock *other, const Edge &edge, uint32_t at) {
    if (other == nullptr) return 20;
    return other->type == kH264Intra ? int32_t{edge.modes[at]} : 21;
  };
  int32_t left = of(column > 0 ? place.now : place.left, left_edge_, row);
  int32_t above = of(row > 0 ? place.now : place.above, *upper_edge_, column);
  uint32_t set = is_8x8 ? 1 : 0;
  Contexts contexts = {All(left, above, set), All(set), All(left, set)};
  int32_t mode = -1;
  if (rare_.Bit(value >= 0, kIsOtherMode, set, contexts)) {
    mode = static_cast<int32_t>(
        rare_.Tree(static_cast<uint32_t>(value), 3, kOtherMode, set, contexts));
  }
  value = static_cast<int8_t>(mode);
  for (uint32_t i = 0; i < (is_8x8 ? 2U : 1U); ++i) {
    left_edge_.modes[row + i] = value;
    upper_edge_->modes[column + i] = value;
  }
  return value;
}

template <class Coder>
uint8_t H264FastModel<Coder>::ChromaMode(const H264Place &place, uint32_t near,
                                         uint8_t value) {
  auto of = [](const H264Macroblock *other) {
    return other == nullptr ? 5 : other->chroma_mode;
  };
  uint32_t type = place.now->type;
  int32_t mode = type == kH264Intra ? int32_t{left_edge_.modes[3]} : 20;
  return static_cast<uint8_t>(rare_.Tree(
      value, 2, kChromaMode, near,
      {All(of(place.left), of(place.above)), All(type), All(mode, near)}));
}

template <class Coder>
bool H264FastModel<Coder>::HasLuma(const H264Place &place, uint32_t near,
                                   bool value) {
  const H264Macroblock &now = *place.now;
  uint32_t quarter = place.block;
  auto of = [](const H264Macroblock *other) {
    return other == nullptr ? 16 : other->luma;
  };
  int32_t before =
      earlier_ == nullptr ? 17 : std::popcount(earlier_->has_ac[0]);
  return rare_.Bit(
      value, kHasLuma, near + (now.is_intra() ? 4 : 0),
      {All(of(place.left), of(place.above), quarter, now.luma, slice_type_),
       All(now.type, quarter, near, now.luma, slice_type_),
       All(before, near, slice_type_)});
}

template <class Coder>
uint8_t H264FastModel<Coder>::HasChroma(const H264Place &place, uint32_t near,
                                        uint32_t near_all, uint8_t value) {
  const H264Macroblock &now = *place.now;
  auto of = [](const auto *other) {
    return other == nullptr ? 4 : other->chroma;
  };
  return static_cast<uint8_t>(
      rare_.Unary(value, 2, kHasChroma, near,
                  {All(near, near_all, now.luma, slice_type_),
                   All(now.type, near, near_all, slice_type_),
                   All(of(place.left), of(place.above), of(right_),
                       std::popcount(now.luma), slice_type_)}));
}

template <class Coder>
int32_t H264FastModel<Coder>::QuantizerChange(const H264Place &,
                                              bool after_change,
                                              int32_t value) {
  auto of = [&](const Seen *seen) {
    return seen == nullptr ? 100 : seen->quantizer - quantizer_;
  };
  uint32_t after = after_change ? 1 : 0;
  // 1, -1, 2, -2 and so on.
  uint32_t code = rare_.Unary(
      value > 0 ? 2 * Magnitude(value) - 1 : 2 * Magnitude(value), 200,
      kQuantizer, after,
      {All(of(left_), of(above_), slice_type_),
       All(of(earlier_), after, slice_type_), All(after, slice_type_)});
  auto half = static_cast<int32_t>(code / 2);
  value = code % 2 == 1 ? half + 1 : -half;
  // It goes round (7.4.5).
  int32_t range = 52 - least_quantizer_;
  quantizer_ = (quantizer_ + value - least_quantizer_ + 4 * range) % range +
               least_quantizer_;
  return value;
}

template <class Coder>
auto H264FastModel<Coder>::AroundOf(const H264Place &place, H264Block kind,
                                    uint32_t rows) -> Around {
  const H264Macroblock &now = *place.now;
  uint32_t block = place.block;
  uint32_t plane = place.plane;
  auto number = static_cast<uint32_t>(kind);
  Around around = {.number = number,
                   .kinds = number * 2 + (now.is_intra() ? 1 : 0),
                   .block = block,
                   .plane = plane,
                   .luma = now.luma,
                   .spots = H264SpotsOf(kind, rows)};
  static constexpr Kept kNone;
  const Kept *left = &kNone;
  const Kept *above = &kNone;
  // Samples have no coefficients.
  auto is_there = [](const H264Macroblock *other) {
    return other != nullptr && other->type != kH264Samples;
  };
  auto look = [&](const Kept *edge, const H264Macroblock *other, auto has,
                  const Kept *&kept, int32_t &count) {
    if (!is_there(other)) return;
    if (has(*other)) kept = edge;
    count = kept->count;
  };
  if (kind == H264Block::kLumaDc || kind == H264Block::kChromaDc) {
    around.left =
        plane == 0 ? &left_edge_.luma_dc : &left_edge_.chroma_dc[plane - 1];
    around.above = plane == 0 ? &upper_edge_->luma_dc
                              : &upper_edge_->chroma_dc[plane - 1];
    auto has = [&](const H264Macroblock &other) { return other.has_dc[plane]; };
    look(around.left, place.left, has, left, around.left_count);
    look(around.above, place.above, has, above, around.upper_count);
  } else {
    bool is_luma = plane == 0;
    uint32_t columns = is_luma ? 4 : 2;
    uint32_t height = is_luma ? 4 : rows;
    uint32_t column = is_luma ? kH264Columns[block] : block % 2;
    uint32_t row = is_luma ? kH264Rows[block] : block / 2;
    uint32_t at = row * columns + column;
    around.left = is_luma ? &left_edge_.luma[row]
                          : &left_edge_.chroma[plane - 1][row];
    around.above = is_luma ? &upper_edge_->luma[column]
                           : &upper_edge_->chroma[plane - 1][column];
    auto has = [&](uint32_t other) {
      return [&, other](const H264Macroblock &macroblock) {
        return (macroblock.has_ac[plane] >> other & 1) != 0;
      };
    };
    look(around.left, column > 0 ? place.now : place.left,
         has(column > 0 ? at - 1 : at + columns - 1), left, around.left_count);
    look(around.above, row > 0 ? place.now : place.above,
         has(row > 0 ? at - columns : at + (height - 1) * columns), above,
         around.upper_count);
    around.others =
        earlier_ == nullptr ? 0 : earlier_->has_ac[plane] >> at & 1;
    if (plane == 2) around.others |= (now.has_ac[1] >> at & 1U) * 2;
  }
  int32_t left_count = around.left_count;
  int32_t upper_count = around.upper_count;
  if (left_count >= 0 || upper_count >= 0) {
    int32_t count = left_count < 0    ? upper_count
                    : upper_count < 0 ? left_count
                                      : (left_count + upper_count + 1) / 2;
    around.count = static_cast<uint32_t>(std::min(count, 15));
  }
  around.beside = Beside(left->sizes, above->sizes);
  return around;
}

template <class Coder>
bool H264FastModel<Coder>::HasAny(const Around &around, bool value) {
  uint32_t kinds = around.kinds * 4 + slice_type_;
  return rare_.Bit(value, kHasAny + around.number, around.count,
                   {All(kinds, around.left_count, around.upper_count),
                    All(kinds, around.others, around.count),
                    All(kinds, around.block, around.luma, around.count / 2)});
}

template <class Coder>
uint32_t H264FastModel<Coder>::Last(const Around &around, uint32_t value) {
  uint32_t kinds = around.kinds * 4 + slice_type_;
  auto bits = static_cast<uint32_t>(std::bit_width(around.spots - 1));
  value = rare_.Tree(value, bits, kLast + around.number, around.count,
                     {All(kinds, around.others, around.count),
                      All(kinds, (quantizer_ + 64) / 4, around.count),
                      All(kinds, around.block, around.plane)});
  // A block of 15 has no 16th.
  return std::min(value, around.spots - 1);
}

template <class Coder>
void H264FastModel<Coder>::Levels(const H264Place &place, H264Block kind,
                                  uint32_t, uint32_t rows, H264Levels &levels) {
  constexpr bool kReads = Coder::reads();
  Around around = AroundOf(place, kind, rows);
  bool is_8x8 = kind == H264Block::kLuma8x8;
  bool is_chroma_dc = kind == H264Block::kChromaDc;
  if ((!is_8x8 || !has_cabac_) && !HasAny(around, levels.count > 0)) return;
  uint32_t last = Last(around, kReads ? 0 : levels.spots[0]);

  std::array<uint8_t, 16> beside;
  for (uint32_t i = 0; i < beside.size(); ++i) {
    beside[i] = kBesideSteps[around.beside[i]];
  }
  uint32_t kinds = around.kinds;
  uint32_t skipped =
      kind == H264Block::kLumaAc || kind == H264Block::kChromaAc ? 1 : 0;
  // Those that are already known, from the last to the first: by where they
  // stand, with three more columns and rows of zeros, and their sum.
  constexpr uint32_t kWide = 11;
  std::array<uint8_t, size_t{kWide} * kWide> known;
  std::fill_n(known.begin(), is_8x8 ? known.size() : size_t{kWide} * 7, 0);
  std::array<uint8_t, 64> sizes;
  std::fill_n(sizes.begin(), is_8x8 ? 64 : 16, 0);
  uint32_t sum = 0;
  uint32_t count = 0;
  uint32_t wanted = kReads ? 0 : levels.count;
  for (uint32_t spot = last + 1; spot-- > 0;) {
    // Which of 16 parts it is in.
    uint32_t part = is_8x8 ? spot / 4 : is_chroma_dc ? spot / (rows / 2) : spot;
    uint32_t at = 0;
    uint32_t near = 2 * sum;
    if (!is_chroma_dc) {
      Spot where = is_8x8 ? kScan8x8[spot] : kScan4x4[spot + skipped];
      at = where.row * kWide + where.column;
      uint32_t next = known[at + 1] + uint32_t{known[at + kWide]};
      uint32_t further = known[at + 2] + uint32_t{known[at + 2 * kWide]} +
                         known[at + kWide + 1];
      uint32_t furthest = known[at + 3] + uint32_t{known[at + 3 * kWide]} +
                          known[at + kWide + 2] + known[at + 2 * kWide + 1];
      near = 2 * next + further + (furthest + 1) / 2;
    }
    uint32_t beside_it = beside[is_8x8 ? spot / 4 : spot];
    bool is_here = !kReads && count < wanted && levels.spots[count] == spot;
    if (spot != last) {
      uint32_t few = std::min(near, 15U);
      uint32_t to_last = std::min((last - spot) / (is_8x8 ? 2 : 1), 7U);
      uint32_t standard = is_8x8 ? kH264Significant8x8[spot] : part;
      if (!coder_.Bit(
              is_here,
              {&not_zero_[0][(kinds * 16 + standard) * 16 + few],
               &not_zero_[1][(kinds * 8 + beside_it) * 16 + few],
               &not_zero_[2][((kinds * 16 + part) * 8 + to_last) * 8 +
                             beside_it]},
              not_zero_weights_[kinds * 16 + few])) {
        continue;
      }
    }

    LevelSize size;
    if (is_here) size = LevelSizeOf(levels.sizes[count]);
    uint32_t near_step = kNearSteps[std::min(near, kMostNear)];
    auto twice = static_cast<int32_t>(count == 0 ? 0 : sum * 2 / count);
    auto mean = static_cast<uint32_t>(Rough(twice));
    std::array<uint32_t, 3> cells = {
        (kinds * 16 + near_step) * 16,
        ((kinds * 8 + std::min(count, 7U)) * 16 + mean) * 16,
        ((kinds * 16 + part) * 8 + beside_it) * 16};
    std::array<FastWeights, 3> &weights = size_weights_[kinds * 16 + near_step];
    uint32_t step = 0;
    while (step < kModelledSteps &&
           coder_.Bit(size.step > step,
                      {&sizes_[0][cells[0] + step], &sizes_[1][cells[1] + step],
                       &sizes_[2][cells[2] + step]},
                      weights[step == 0 ? 0 : step < 3 ? 1 : 2])) {
      ++step;
    }
    if (step == kModelledSteps) {
      while (step < LevelSize::kMostStep &&
             coder_.Plain(size.step > step ? 1 : 0, 1) != 0) {
        ++step;
      }
    }
    uint32_t rest = 0;
    if (uint32_t bits = LevelSizeBits(step); bits > 0) {
      uint32_t row = ((kinds * 8 + near_step / 2) * 16 +
                      std::min(step - LevelSize::kExact, 15U)) *
                     4;
      // The first two of them behind a 1.
      uint32_t node = 1;
      while (bits > 0 && node < 4) {
        --bits;
        bool bit = coder_.Bit((size.rest >> bits & 1) != 0,
                              large_bits_[row + node]);
        node = node * 2 + (bit ? 1 : 0);
      }
      rest = node - (node < 4 ? 2 : 4);
      while (bits > 0) {
        uint32_t some = std::min(bits, PlainBits::kMost);
        bits -= some;
        rest = rest << some | coder_.Plain(size.rest >> bits, some);
      }
    }
    uint32_t level = LevelOf({.step = step, .rest = rest});
    if constexpr (kReads) levels.Add(spot, level, false);
    auto kept = static_cast<uint8_t>(std::min(level, kMostSize));
    known[at] = kept;
    sizes[spot] = kept;
    sum += kept;
    ++count;
  }

  uint64_t signs = 0;
  for (uint32_t i = 0; i < count; i += PlainBits::kMost) {
    auto some = static_cast<uint32_t>(levels.signs >> i & 0xFFFF);
    signs |= uint64_t{coder_.Plain(some, std::min(count - i, PlainBits::kMost))}
             << i;
  }
  if constexpr (kReads) levels.signs = signs;

  Kept kept;
  kept.count = static_cast<uint8_t>(is_8x8 ? (count + 3) / 4 : count);
  for (uint32_t i = 0; i < 16; ++i) {
    uint32_t size = sizes[i];
    if (is_8x8) {
      auto four = std::span(sizes).subspan(size_t{4} * i, 4);
      // Beside() would have no room for more.
      size = std::min((four[0] + four[1] + four[2] + four[3] + 1U) / 2, 31U);
    }
    kept.sizes[i] = static_cast<uint8_t>(size);
  }
  *around.left = kept;
  *around.above = kept;
  if (is_8x8) {
    left_edge_.luma[kH264Rows[place.block] + 1] = kept;
    upper_edge_->luma[kH264Columns[place.block] + 1] = kept;
  }
}

template class H264FastModel<FastReader>;
template class H264FastModel<FastWriter>;

}  // namespace refold
