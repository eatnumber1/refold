// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_deep_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/h264_foresight.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_measures.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/h264_transform.h"

namespace refold {
namespace {

using h264_measures::All;
using h264_measures::kScan4x4;
using h264_measures::kScan8x8;
using h264_measures::LastOf;
using h264_measures::LevelAt;
using h264_measures::Magnitude;
using h264_measures::Rough;
using h264_measures::RoughWithSign;
using h264_measures::Spot;
using h264_measures::SumAround;

// The kinds of bits.
enum Kind : uint32_t {
  kSkipped,
  kEnd,
  kPadding,
  kSamples,
  kTransform,
  kType,
  kQuarterType,
  kReference,
  // And the next, for the second coordinate. So for the sign.
  kMotionSize,
  kMotionBits = kMotionSize + 2,
  kMotionRest,
  kMotionSign,
  kMode = kMotionSign + 2,
  kChromaMode,
  kHasLuma,
  kHasChroma,
  kQuantizer,
  kLongLevel,
  kLongRest,
  // Of each of these there are six, one for each kind of block.
  kHasAny,
  kLast = kHasAny + 6,
  kNotZero = kLast + 6,
  kAboveOne = kNotZero + 6,
  kAboveTwo = kAboveOne + 6,
  kAboveMore = kAboveTwo + 6,
  kSign = kAboveMore + 6,
  kOnlyFirst = kSign + 6,
  kEndOfKinds,
};
static_assert(kEndOfKinds <= H264DeepModel<ExactFloat>::kKinds);

// Coefficients from here on are coded as a number.
constexpr int32_t kLongFrom = 16;

}  // namespace

template <class Float>
void H264DeepModel<Float>::Begin(const H264ParameterSets::Slice &slice) {
  decoder_.Begin(slice);
  history_.Begin(slice);
  foresight_.Begin(slice);
  slice_type_ = static_cast<uint32_t>(slice.header.type);
  has_cabac_ = slice.parameters.has_cabac;
  slice_quantizer_ = slice.header.quantizer;
}

template <class Float>
bool H264DeepModel<Float>::Bit(bool value, uint32_t kind, uint32_t set,
                               Contexts contexts, Opinions opinions) {
  std::array<uint32_t, DeepCoder<Float>::kMostContexts> all;
  size_t count = 0;
  for (uint32_t context : contexts) all[count++] = context * 4 + slice_type_;
  all[count++] = slice_type_;
  return coder_.Bit(value, kind, set, std::span(all).first(count), opinions);
}

template <class Float>
bool H264DeepModel<Float>::HeadBit(const H264Place &place, Foresight::Head head,
                                   size_t at, bool value, uint32_t kind,
                                   uint32_t set, Contexts contexts) {
  std::array<Float, 1> opinion = {foresight_.OfHead(place, head, at)};
  value = Bit(value, kind, set, contexts, opinion);
  foresight_.LearnHead(value);
  return value;
}

template <class Float>
bool H264DeepModel<Float>::BitOf(uint32_t at, bool value, uint32_t kind,
                                 uint32_t set, Contexts contexts,
                                 Opinions opinions) {
  std::array<uint32_t, DeepCoder<Float>::kMostContexts> all;
  size_t count = 0;
  for (uint32_t context : contexts) {
    all[count++] = (context * 256 + at) * 4 + slice_type_;
  }
  all[count++] = at * 4 + slice_type_;
  return coder_.Bit(value, kind, set, std::span(all).first(count), opinions);
}

template <class Float>
uint32_t H264DeepModel<Float>::Unary(uint32_t value, uint32_t most,
                                     uint32_t kind, uint32_t set,
                                     Contexts contexts) {
  for (uint32_t i = 0; i < most; ++i) {
    if (!BitOf(i, value > i, kind, set, contexts)) return i;
  }
  return most;
}

template <class Float>
template <class Code>
uint32_t H264DeepModel<Float>::Tree(uint32_t value, uint32_t bits, Code code) {
  // The bits so far, behind a 1.
  uint32_t node = 1;
  for (uint32_t i = bits; i-- > 0;) {
    node = node * 2 + (code(node, (value >> i & 1) != 0) ? 1 : 0);
  }
  return node - (1U << bits);
}

template <class Float>
uint32_t H264DeepModel<Float>::Tree(uint32_t value, uint32_t bits,
                                    uint32_t kind, uint32_t set,
                                    Contexts contexts) {
  return Tree(value, bits, [&](uint32_t node, bool bit) {
    return BitOf(node, bit, kind, set, contexts);
  });
}

template <class Float>
uint32_t H264DeepModel<Float>::Rest(uint32_t value, uint32_t count,
                                    uint32_t kind) {
  uint32_t result = 0;
  for (uint32_t i = count; i-- > 0;) {
    result = result * 2 + (Bit((value >> i & 1) != 0, kind, 0, {i}) ? 1 : 0);
  }
  return result;
}

template <class Float>
bool H264DeepModel<Float>::Skipped(const H264Place &place, uint32_t near,
                                   bool value) {
  // The decoder has the quantizer of the macroblock before.
  history_.Enter(place, decoder_.quantizer());
  skip_ = foresight_.OfSkip(place);
  auto is_skipped = [](const H264Seen *seen) {
    return seen != nullptr && seen->macroblock.type == kH264Skipped;
  };
  const H264Seen *right = history_.At(1, -1);
  int32_t corners =
      (is_skipped(right) ? 1 : 0) + (is_skipped(history_.At(-1, -1)) ? 2 : 0);
  int32_t left = H264History::TypeOf(history_.left());
  int32_t above = H264History::TypeOf(history_.above());
  int32_t coded = history_.earlier() == nullptr
                      ? 0
                      : history_.earlier()->macroblock.luma +
                            16 * history_.earlier()->macroblock.chroma;
  int32_t before = H264History::TypeOf(history_.earlier());
  value = HeadBit(
      place, Foresight::Head::kSkipped, slice_type_, value, kSkipped, near,
      {All(near), All(left, above), All(near, corners), All(before, near),
       All(left, above, H264History::TypeOf(right)), All(coded, near, corners),
       0x10000U + skip_.coarse, 0x20000U + skip_.coarser,
       All(near, skip_.coarse)});
  if (value) history_.now().macroblock.type = kH264Skipped;
  return decoder_.Skipped(place, near, value);
}

template <class Float>
bool H264DeepModel<Float>::EndOfSlice(const H264Place &place, bool value) {
  // The walk is done with it.
  history_.now().macroblock = *place.now;
  // Most slices end with the picture, and others often with a row.
  bool is_last = place.macroblock + 1 == history_.size();
  bool ends_row = (place.macroblock + 1) % history_.width() == 0;
  uint32_t set = is_last ? 2 : ends_row ? 1 : 0;
  value = Bit(value, kEnd, set, {set});
  decoder_.EndOfSlice(place, value);
  return value;
}

template <class Float>
uint8_t H264DeepModel<Float>::Padding(uint8_t value) {
  return static_cast<uint8_t>(Tree(value, 8, kPadding, 0, {}));
}

template <class Float>
void H264DeepModel<Float>::Samples(std::span<uint8_t> samples) {
  for (uint8_t &sample : samples) {
    sample = static_cast<uint8_t>(Tree(sample, 8, kSamples, 0, {}));
  }
  decoder_.Samples(samples);
}

template <class Float>
bool H264DeepModel<Float>::Transform8x8(const H264Place &place, uint32_t near,
                                        bool value) {
  int32_t type = place.now->type;
  int32_t luma = place.now->luma;
  int32_t before = history_.earlier() == nullptr            ? 2
                   : history_.earlier()->macroblock.has_8x8 ? 1
                                                            : 0;
  int32_t left = H264History::TypeOf(history_.left());
  int32_t above = H264History::TypeOf(history_.above());
  return HeadBit(
      place, Foresight::Head::k8x8, near, value, kTransform, near,
      {All(near), All(near, type), All(near, luma), All(before, near),
       All(left, above, near), All(type, luma, near)});
}

template <class Float>
uint8_t H264DeepModel<Float>::Type(const H264Place &place, uint32_t near,
                                   uint8_t value) {
  // A slice of I does not say what is skipped.
  if (slice_type_ == static_cast<uint32_t>(H264SliceType::kI)) {
    history_.Enter(place, decoder_.quantizer());
    foresight_.Enter();
    skip_ = {};
  }
  int32_t left = H264History::TypeOf(history_.left());
  int32_t above = H264History::TypeOf(history_.above());
  int32_t before = H264History::TypeOf(history_.earlier());
  int32_t coded = history_.earlier() == nullptr
                      ? 0
                      : history_.earlier()->macroblock.luma +
                            16 * history_.earlier()->macroblock.chroma;
  int32_t corner = H264History::TypeOf(history_.At(1, -1));
  auto head = slice_type_ == static_cast<uint32_t>(H264SliceType::kB)
                  ? Foresight::Head::kTypeOfB
                  : Foresight::Head::kType;
  value = static_cast<uint8_t>(Tree(value, 6, [&](uint32_t node, bool bit) {
    std::array<Float, 1> opinion = {foresight_.OfHead(place, head, node)};
    bit = BitOf(node, bit, kType, near,
                {All(near), All(left, above), All(left), All(above),
                 All(before), All(left, above, corner), All(coded, before),
                 0x10000U + skip_.coarse, 0x20000U + skip_.coarser},
                opinion);
    foresight_.LearnHead(bit);
    return bit;
  }));
  return decoder_.Type(place, near, value);
}

template <class Float>
bool H264DeepModel<Float>::OnlyFirst(const H264Place &, bool value) {
  return Bit(value, kOnlyFirst, 0,
             {All(H264History::TypeOf(history_.left()),
                  H264History::TypeOf(history_.above())),
              0});
}

template <class Float>
uint8_t H264DeepModel<Float>::QuarterType(const H264Place &place,
                                          uint8_t value) {
  uint32_t at = place.block;
  auto type_of = [&](uint32_t quarter) {
    return at > quarter ? int32_t{history_.now().quarter_types[quarter]} : 20;
  };
  int32_t last = at == 0 ? 20 : history_.now().quarter_types[at - 1];
  value = static_cast<uint8_t>(
      Tree(value, 4, kQuarterType, at,
           {All(at), All(last), All(at, type_of(0), type_of(1), type_of(2)),
            All(H264History::TypeOf(history_.left()),
                H264History::TypeOf(history_.above()))}));
  // Whatever is read, it is a type: the decoder makes a picture of it.
  bool is_b = slice_type_ == static_cast<uint32_t>(H264SliceType::kB);
  value = std::min(value, is_b ? uint8_t{12} : uint8_t{3});
  history_.now().quarter_types[at] = value;
  return decoder_.QuarterType(place, value);
}

template <class Float>
uint32_t H264DeepModel<Float>::Reference(const H264Place &place, uint32_t near,
                                         uint32_t value) {
  uint32_t list = place.list;
  uint32_t quarter = place.row / 2 * 2 + place.column / 2;
  auto of = [&](const H264Macroblock *macroblock, uint32_t at) {
    return macroblock == nullptr ? -3
                                 : int32_t{macroblock->references[list][at]};
  };
  auto of_seen = [&](const H264Seen *seen, uint32_t at) {
    return of(seen == nullptr ? nullptr : &seen->macroblock, at);
  };
  int32_t left = quarter % 2 == 1 ? of(place.now, quarter - 1)
                                  : of(place.left, quarter + 1);
  int32_t above = quarter / 2 == 1 ? of(place.now, quarter - 2)
                                   : of(place.above, quarter + 2);
  int32_t corner = of_seen(history_.At(1, -1), 2);
  int32_t type = place.now->type;
  int32_t first = quarter == 0 ? 9 : of(place.now, 0);
  return Unary(
      value, 32, kReference, near,
      {All(near, list), All(left, above, list), All(left, above, corner, list),
       All(left, list, 1), All(above, list, 2), All(type, quarter, list),
       All(of_seen(history_.earlier(), quarter), list, 3),
       All(left, above, type, list), All(first, quarter, list, 4)});
}

template <class Float>
int32_t H264DeepModel<Float>::Motion(const H264Place &place,
                                     uint32_t coordinate, uint32_t near,
                                     int32_t value) {
  uint32_t list = place.list;
  uint32_t at = place.row * 4 + place.column;
  auto of = [&](const H264Macroblock *macroblock, uint32_t in_list,
                uint32_t block) {
    return macroblock == nullptr
               ? 0
               : int32_t{macroblock->motion[in_list][block][coordinate]};
  };
  auto of_seen = [&](const H264Seen *seen, uint32_t block) {
    return of(seen == nullptr ? nullptr : &seen->macroblock, list, block);
  };
  int32_t left = place.column > 0 ? of(place.now, list, at - 1)
                                  : of(place.left, list, at + 3);
  int32_t above = place.row > 0 ? of(place.now, list, at - 4)
                                : of(place.above, list, at + 12);
  int32_t before = of_seen(history_.earlier(), at);
  int32_t other_list = of(place.now, 1 - list, at);
  int32_t corner = of_seen(history_.At(1, -1), 12);
  int32_t horizontal = coordinate == 0 ? 0 : horizontal_;
  auto sum = Rough(static_cast<int32_t>(Magnitude(left) + Magnitude(above)));
  auto size = static_cast<int32_t>(place.columns * 8 + place.rows);
  int32_t type = place.now->type;
  auto reference = int32_t{
      place.now->references[list][place.row / 2 * 2 + place.column / 2]};
  int32_t l = Rough(left);
  int32_t a = Rough(above);
  int32_t h = Rough(horizontal);

  typename Foresight::Motion seen =
      foresight_.OfMotion(place, coordinate, horizontal);
  auto [found, found_with] = seen.found;

  // How many bits its size has, those below the first, and its sign.
  uint32_t magnitude = Magnitude(value);
  auto length = static_cast<uint32_t>(std::bit_width(magnitude));
  auto set = static_cast<uint32_t>(std::min(sum, 7));
  uint32_t bits = 0;
  while (
      bits < 16 &&
      BitOf(bits, length > bits, kMotionSize + coordinate, set,
            {All(sum), All(sum, h, coordinate), All(l, a), All(size, sum),
             All(reference, sum, list), All(Rough(before), sum),
             All(Rough(other_list), list, sum), All(l, a, h, size),
             All(type, sum), All(Rough(corner), sum, h), All(h, size),
             0x10000U + seen.sizes[0], 0x20000U + seen.sizes[1],
             0x30000U + seen.sizes[2], 0x40000U + found, 0x50000U + found_with},
            foresight_.OfMotionSize(bits))) {
    ++bits;
  }
  if (bits == 0) {
    if (coordinate == 0) horizontal_ = 0;
    return decoder_.Motion(place, coordinate, near, 0);
  }
  uint32_t result = 1;
  for (uint32_t i = bits - 1; i-- > 0;) {
    bool bit = (magnitude >> i & 1) != 0;
    if (i + 7 >= bits) {
      uint32_t so_far = All(bits, result);
      bit = Bit(
          bit, kMotionBits, bits,
          {found * 97 + so_far, found_with * 89 + so_far, All(bits, result, 1),
           All(bits, result, sum), All(bits, result, l, a)},
          foresight_.OfMotionBit(result, i));
    } else {
      bit = Rest(bit ? 1 : 0, 1, kMotionRest) != 0;
    }
    result = result * 2 + (bit ? 1 : 0);
  }
  int32_t left_sign = RoughWithSign(left);
  int32_t above_sign = RoughWithSign(above);
  int32_t horizontal_sign = RoughWithSign(horizontal);
  const std::array<int32_t, 4> &with_sign = seen.near;
  bool is_negative = Bit(
      value < 0, kMotionSign + coordinate, coordinate,
      {All(left_sign, above_sign, coordinate), All(horizontal_sign, coordinate),
       All(RoughWithSign(other_list), list, coordinate),
       All(RoughWithSign(before), coordinate),
       All(left_sign, above_sign, horizontal_sign, coordinate),
       All(with_sign[0], with_sign[1]), All(with_sign[2], with_sign[3]),
       All(with_sign[0]), All(with_sign[1], with_sign[2]),
       All(with_sign[0], with_sign[1], with_sign[2]), 0x40000U + found,
       0x50000U + found_with},
      foresight_.OfMotionSign(result));
  int32_t moved = is_negative ? -static_cast<int32_t>(result)
                              : static_cast<int32_t>(result);
  if (coordinate == 0) horizontal_ = moved;
  return decoder_.Motion(place, coordinate, near, moved);
}

template <class Float>
int8_t H264DeepModel<Float>::IntraMode(const H264Place &place, int8_t value) {
  uint32_t block = place.block;
  uint32_t column = kH264Columns[block];
  uint32_t row = kH264Rows[block];
  int32_t left = column > 0 ? history_.ModeOf(&history_.now(), column - 1, row)
                            : history_.ModeOf(history_.left(), 3, row);
  int32_t above = row > 0 ? history_.ModeOf(&history_.now(), column, row - 1)
                          : history_.ModeOf(history_.above(), column, 3);
  int32_t last = block == 0 ? 20 : history_.now().modes[block - 1];
  uint32_t is_8x8 = place.now->has_8x8 ? 1 : 0;
  std::array<uint32_t, 2> seen = foresight_.OfMode(place);
  uint32_t mode =
      Tree(static_cast<uint32_t>(value + 1), 4, kMode, is_8x8,
           {All(is_8x8), All(left, above, is_8x8), All(left, is_8x8),
            All(above, is_8x8), All(block, is_8x8), All(last, is_8x8),
            0x10000U + seen[0], 0x20000U + seen[1], All(left, above, seen[0])});
  value = static_cast<int8_t>(static_cast<int32_t>(mode) - 1);
  std::ranges::fill(std::span(history_.now().modes)
                        .subspan(block, place.now->has_8x8 ? 4 : 1),
                    value);
  return decoder_.IntraMode(place, value);
}

template <class Float>
uint8_t H264DeepModel<Float>::ChromaMode(const H264Place &place, uint32_t near,
                                         uint8_t value) {
  auto of = [](const H264Macroblock *macroblock) {
    return macroblock == nullptr ? 5 : int32_t{macroblock->chroma_mode};
  };
  int32_t type = place.now->type;
  int32_t mode = type == kH264Intra ? history_.now().modes[0] : type;
  return static_cast<uint8_t>(
      Tree(value, 2, kChromaMode, near,
           {All(near), All(of(place.left), of(place.above)), All(type),
            All(mode), All(mode, near)}));
}

template <class Float>
bool H264DeepModel<Float>::HasLuma(const H264Place &place, uint32_t near,
                                   bool value) {
  uint32_t quarter = place.block;
  const H264Macroblock &now = *place.now;
  // How many blocks have coefficients.
  auto blocks_of = [](const H264Seen *seen) {
    return seen == nullptr ? 17 : std::popcount(seen->macroblock.has_ac[0]);
  };
  auto luma_of = [](const H264Macroblock *macroblock) {
    return macroblock == nullptr ? 16 : int32_t{macroblock->luma};
  };
  int32_t type = now.type;
  int32_t luma = now.luma;
  int32_t before =
      history_.earlier() == nullptr ? 16 : history_.earlier()->macroblock.luma;
  auto motion_of = [&](size_t list) {
    return Rough(now.motion[list][0][0]) + Rough(now.motion[list][0][1]);
  };
  std::array<uint32_t, 3> seen = foresight_.OfLuma(place, near);
  uint32_t is_intra = now.is_intra() ? 1 : 0;
  return HeadBit(
      place, Foresight::Head::kLuma, quarter * 2 + is_intra, value, kHasLuma,
      near + 4 * is_intra,
      {All(near, type), All(near, quarter, luma),
       All(luma_of(place.left), luma_of(place.above), quarter, luma),
       All(before, quarter, near),
       All(blocks_of(history_.left()) / 2, blocks_of(history_.above()) / 2,
           quarter, luma),
       All(blocks_of(history_.earlier()) / 2, near),
       All(type, quarter, near, luma),
       All(now.references[0][quarter], now.references[1][quarter], near),
       All(motion_of(0), motion_of(1), near), 0x10000U + seen[0],
       0x20000U + seen[1], 0x30000U + seen[2]});
}

template <class Float>
uint8_t H264DeepModel<Float>::HasChroma(const H264Place &place, uint32_t near,
                                        uint32_t near_all, uint8_t value) {
  auto of = [](const H264Seen *seen) {
    return seen == nullptr ? 3 : int32_t{seen->macroblock.chroma};
  };
  const H264Macroblock &now = *place.now;
  int32_t luma = now.luma;
  int32_t before = of(history_.earlier());
  return static_cast<uint8_t>(
      Unary(value, 2, kHasChroma, near,
            {All(near, near_all), All(near, near_all, luma),
             All(now.type, near, near_all), All(before, near, near_all),
             All(of(history_.left()), of(history_.above()),
                 of(history_.At(1, -1)), std::popcount(now.luma)),
             All(before, luma, now.is_intra() ? 1 : 0, 3)}));
}

template <class Float>
int32_t H264DeepModel<Float>::QuantizerChange(const H264Place &place,
                                              bool after_change,
                                              int32_t value) {
  auto of = [&](const H264Seen *seen) {
    return seen == nullptr ? 100 : seen->quantizer - decoder_.quantizer();
  };
  int32_t quantizer = decoder_.quantizer();
  const H264Macroblock &now = *place.now;
  int32_t changed = quantizer - slice_quantizer_;
  int32_t left = of(history_.left());
  int32_t above = of(history_.above());
  int32_t before = of(history_.earlier());
  uint32_t after = after_change ? 1 : 0;
  std::array<uint32_t, 3> seen = foresight_.OfQuantizer(place, after);
  // 1, -1, 2, -2 and so on.
  uint32_t code =
      Unary(value > 0 ? 2 * Magnitude(value) - 1 : 2 * Magnitude(value), 200,
            kQuantizer, after,
            {All(after), All(changed), All(left, above), All(above),
             All(before), All(now.type, after),
             All(std::popcount(now.luma) + std::popcount(now.chroma), after),
             All(above, before), All(changed, after, now.is_intra() ? 1 : 0),
             0x10000U + seen[0], 0x20000U + seen[1], 0x30000U + seen[2]});
  auto half = static_cast<int32_t>(code / 2);
  value = code % 2 == 1 ? half + 1 : -half;
  foresight_.LearnQuantizer(value);
  decoder_.QuantizerChange(place, after_change, value);
  history_.now().quantizer = decoder_.quantizer();
  return value;
}

template <class Float>
bool H264DeepModel<Float>::HasAny(const H264Place &place, H264Block kind,
                                  const Block &block, bool value) {
  const H264Macroblock &now = *place.now;
  int32_t blocks_of_luma =
      kind == H264Block::kChromaAc ? std::popcount(now.has_ac[0]) / 4 : 0;
  int32_t kinds = block.kinds;
  int32_t near = block.count_near;
  int32_t type = now.type;
  uint32_t number = place.block;
  size_t at = static_cast<size_t>(kind) * 16 + std::min(number, 15U);
  return HeadBit(
      place, Foresight::Head::kAny, at, value,
      kHasAny + static_cast<uint32_t>(kind), static_cast<uint32_t>(near),
      {All(kinds, near),
       All(kinds, block.near.left.count, block.near.above.count),
       All(kinds, block.near.before.count, near),
       All(kinds, block.quantizer, near), All(kinds, block.blocks, number),
       All(kinds, block.near.other.count, near, blocks_of_luma),
       All(kinds, type, near), All(kinds, block.motion, near),
       All(kinds, block.blocks, near, now.luma), All(kinds, block.expected),
       All(kinds, block.expected, near),
       All(kinds, block.expected, type, block.blocks)});
}

template <class Float>
bool H264DeepModel<Float>::Coefficients(const H264Place &place, H264Block kind,
                                        uint32_t near_blocks, uint32_t rows,
                                        std::span<int32_t> values) {
  const H264Macroblock &now = *place.now;
  auto number = static_cast<uint32_t>(kind);
  auto plane = static_cast<int32_t>(place.plane);
  size_t size = values.size();
  bool is_8x8 = kind == H264Block::kLuma8x8;
  bool is_chroma_dc = kind == H264Block::kChromaDc;
  bool is_dc = is_chroma_dc || kind == H264Block::kLumaDc;
  bool is_ac = kind == H264Block::kLumaAc || kind == H264Block::kChromaAc;

  Block block;
  block.near = history_.NeighboursOf(place, kind, rows, size);
  const H264History::Neighbours &near = block.near;
  // Every context has the kind of block and of macroblock.
  int32_t kinds =
      static_cast<int32_t>(number) * 4 + (!now.is_intra()          ? 0
                                          : now.type == kH264Intra ? 1
                                                                   : 2);
  block.kinds = kinds;
  int32_t type = now.type;
  int32_t quantizer = (decoder_.quantizer() + 128) / 2;
  block.quantizer = quantizer;
  int32_t left = near.left.count;
  int32_t above = near.above.count;
  int32_t count_near = 15;
  if (is_8x8) {
    if (left >= 0 || above >= 0) {
      count_near = Rough(std::max(left, 0) + std::max(above, 0));
    }
  } else if (left >= 0 || above >= 0) {
    count_near = left < 0 ? above : above < 0 ? left : (left + above + 1) / 2;
    count_near = std::min(count_near, 15);
  }
  block.count_near = count_near;
  auto set_near = static_cast<uint32_t>(count_near);
  int32_t motion =
      std::min(Rough(now.motion[0][0][0]) + Rough(now.motion[0][0][1]), 6);
  block.motion = motion;
  // How many blocks before this one have coefficients.
  if (!is_dc) {
    for (uint32_t i = 0; i < place.block; ++i) {
      uint32_t at = plane == 0 ? kH264Rows[i] * 4U + kH264Columns[i] : i;
      block.blocks += now.has_ac[place.plane] >> at & 1;
    }
  }
  int32_t blocks = block.blocks;
  bool is_seen = foresight_.BeginBlock(place, kind);
  int32_t expected = is_seen ? foresight_.OfBlock() : -1;
  block.expected = expected;

  // The last that is not 0. A block that reads has none before.
  uint32_t last = 0;
  bool has_any = false;
  if (coder_.reads()) {
    std::ranges::fill(values, 0);
  } else {
    for (size_t i = 0; i < size; ++i) {
      if (values[i] == 0) continue;
      last = static_cast<uint32_t>(i);
      has_any = true;
    }
  }
  if (!is_8x8 || !has_cabac_) {
    has_any = HasAny(place, kind, block, has_any);
    if (!has_any) return false;
  }

  auto last_of = [](const H264History::Neighbour &one) {
    return LastOf(one.levels);
  };
  int32_t last_left = last_of(near.left);
  int32_t last_above = last_of(near.above);
  int32_t step = is_8x8 ? 3 : 0;
  uint32_t bits = size > 16 ? 6 : size > 8 ? 4 : size > 4 ? 3 : 2;
  last = Tree(last, bits, kLast + number, set_near,
              {All(kinds, count_near),
               All(kinds, last_left >> step, last_above >> step),
               All(kinds, std::max(last_left, last_above) >> (is_8x8 ? 1 : 0)),
               All(kinds, last_of(near.before) >> (is_8x8 ? 2 : 0), count_near),
               All(kinds, quantizer, count_near),
               All(kinds, last_of(near.other), count_near), All(kinds, type),
               All(kinds, place.block, plane), All(kinds, blocks, count_near),
               All(kinds, expected), All(kinds, expected, count_near),
               All(kinds, motion, quantizer)});
  // A block of 15 has no 16th.
  last = std::min(last, static_cast<uint32_t>(size - 1));

  // From the last to the first.
  typename Foresight::Known known;
  known.last = static_cast<int32_t>(last);
  for (size_t i = last + 1; i-- > 0;) {
    Spot spot;
    if (!is_chroma_dc) {
      spot = is_8x8 ? kScan8x8[i] : kScan4x4[i + (is_ac ? 1 : 0)];
    }
    size_t x = spot.column;
    size_t y = spot.row;
    const auto &levels = known.levels;
    int32_t next = std::min(levels[y][x + 1] + levels[y + 1][x], 15);
    int32_t beyond = std::min(
        levels[y][x + 2] + levels[y + 2][x] + levels[y + 1][x + 1], 15);
    if (is_chroma_dc) {
      next = std::min(known.sum, 15);
      beyond = 0;
    }
    int32_t both = next + beyond;
    int32_t few = std::min(both, 6);
    auto at = static_cast<int32_t>(is_chroma_dc ? i / (rows / 2) : i);
    int32_t spot_kind = kinds * 64 + at;
    int32_t level_left = LevelAt(near.left.levels, i);
    int32_t level_above = LevelAt(near.above.levels, i);
    int32_t level_before = LevelAt(near.before.levels, i);
    int32_t level_other = LevelAt(near.other.levels, i);
    int32_t around =
        Rough(SumAround(near.left.levels, i) + SumAround(near.above.levels, i));
    int32_t around_before = Rough(SumAround(near.before.levels, i));
    int32_t some = std::min(known.count, 7);
    int32_t mean = known.count == 0 ? 0 : Rough(known.sum * 2 / known.count);
    auto set = static_cast<uint32_t>(std::min(next + (beyond + 1) / 2, 15));
    int32_t to_last = static_cast<int32_t>(last) - static_cast<int32_t>(i);
    int32_t &value = values[i];
    typename Foresight::Level level_seen;
    if (is_seen) level_seen = foresight_.OfLevel(i, known, next, beyond);
    auto [coarse, fine] = level_seen;
    // Whether its size is more than `level`.
    auto is_above = [&](int32_t level, bool bit, uint32_t bit_kind,
                        Contexts contexts) {
      if (!is_seen) return Bit(bit, bit_kind + number, set, contexts);
      std::array<Float, 1> opinion = {
          foresight_.OfLevelBit(static_cast<size_t>(std::min(level, 6)))};
      bit = Bit(bit, bit_kind + number, set, contexts, opinion);
      foresight_.LearnLevelBit(bit);
      return bit;
    };

    // The last is not 0.
    if (i != last &&
        !is_above(
            0, value != 0, kNotZero,
            {All(spot_kind), All(spot_kind, some), All(spot_kind, next, beyond),
             All(kinds, next, beyond, x + y),
             All(spot_kind, level_left, level_above), All(spot_kind, around),
             All(spot_kind, around, few),
             All(spot_kind, level_before, std::min(next, 3)),
             All(spot_kind, level_other, std::min(next, 3)),
             All(spot_kind, quantizer), All(spot_kind, last),
             All(spot_kind, known.large, some), All(spot_kind, coarse),
             All(spot_kind, coarse, few), All(kinds, coarse, around, few),
             All(spot_kind, fine), All(kinds, fine, to_last),
             All(spot_kind, around_before, around),
             All(spot_kind, plane, type)})) {
      value = 0;
      if (is_seen) foresight_.Learn(0);
      continue;
    }

    int32_t magnitude = static_cast<int32_t>(
        std::min<uint32_t>(Magnitude(value), kH264MostCoefficient));
    int32_t level = 1;
    while (level < kLongFrom) {
      uint32_t bit_kind = level == 1   ? kAboveOne
                          : level == 2 ? kAboveTwo
                                       : kAboveMore;
      if (!is_above(
              level, magnitude > level, bit_kind,
              {All(spot_kind, level), All(kinds, level, next, beyond),
               All(kinds, level, mean, some),
               All(spot_kind, level, std::min(level_left + level_above, 8)),
               All(spot_kind, level, around), All(kinds, level, around, next),
               All(kinds, level, level_before, level_other),
               All(spot_kind, level, quantizer),
               All(kinds, level, known.large, some),
               All(kinds, level, count_near, mean),
               All(spot_kind, level, coarse), All(kinds, level, coarse, both),
               All(kinds, level, coarse, around), All(kinds, level, fine),
               All(spot_kind, std::min(level, 5), fine),
               All(spot_kind, level, around_before)})) {
        break;
      }
      ++level;
    }
    if (level == kLongFrom) {
      // One more than what is above it, as how many bits it has, and those.
      uint32_t rest = static_cast<uint32_t>(magnitude - kLongFrom) + 1;
      uint32_t length = Unary(static_cast<uint32_t>(std::bit_width(rest)) - 1,
                              25, kLongLevel, number, {All(kinds), All(mean)});
      rest = 1U << length | Rest(rest, length, kLongRest);
      level += static_cast<int32_t>(rest - 1);
    }
    bool is_negative = value < 0;
    int32_t sign = is_seen ? foresight_.OfSign() : 0;
    if (sign == 0) sign = 40;
    std::array<Float, 1> opinion;
    if (is_seen) opinion[0] = foresight_.OfSignBit(level);
    is_negative =
        Bit(is_negative, kSign + number, static_cast<uint32_t>(sign & 15),
            {All(sign), All(sign, std::min(level, 4)), All(sign, kinds),
             All(sign, spot_kind), All(sign, type), All(sign, quantizer)},
            std::span(opinion).first(is_seen ? 1 : 0));
    if (is_seen) foresight_.LearnSignBit(is_negative);
    value = is_negative ? -level : level;
    if (is_seen) foresight_.Learn(value);
    ++known.count;
    known.large += level > 1 ? 1 : 0;
    known.sum += std::min(level, 255);
    known.levels[y][x] = std::min(level, 15);
  }

  history_.Keep(place, kind, values);
  decoder_.Coefficients(place, kind, near_blocks, rows, values);
  return true;
}

template class H264DeepModel<ExactFloat>;
template class H264DeepModel<SoftFloat>;

}  // namespace refold
