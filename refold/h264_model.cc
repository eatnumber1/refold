// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <utility>

#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_measures.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder.h"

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
  kTransform,
  kType,
  kQuarterType,
  kReference,
  // And the next, for the second coordinate. So for the sign.
  kMotionSize,
  kMotionBits = kMotionSize + 2,
  kMotionSign,
  kMode = kMotionSign + 2,
  kChromaMode,
  kHasLuma,
  kHasChroma,
  kQuantizer,
  kLongLevel,
  // Of each of these there are six, one for each kind of block.
  kHasAny,
  kLast = kHasAny + 6,
  kNotZero = kLast + 6,
  kAboveOne = kNotZero + 6,
  kAboveTwo = kAboveOne + 6,
  kAboveMore = kAboveTwo + 6,
  kSign = kAboveMore + 6,
  kEndOfKinds = kSign + 6,
};
static_assert(kEndOfKinds <= H264Model::kKinds);

// Coefficients from here on are coded as a number.
constexpr int32_t kLongFrom = 15;

// How much a fit is, in half steps of a power of two from a 64th of a step on.
int32_t SizeOfFit(int32_t fit) {
  uint32_t size = Magnitude(fit) >> 4;
  auto bits = static_cast<int32_t>(std::bit_width(size));
  int32_t half = bits > 1 ? static_cast<int32_t>(size >> (bits - 2) & 1) : 0;
  return std::min(bits * 2 + half, 31);
}

}  // namespace

void H264Model::Begin(const H264ParameterSets::Slice &slice) {
  history_.Begin(slice);
  sees_ = H264Decoder::Knows(slice);
  if (sees_) {
    if (decoder_.BeginsPicture(slice)) macroblocks_ += history_.size();
    decoder_.Begin(slice);
    signs_.Begin(slice);
  }
  slice_type_ = static_cast<uint32_t>(slice.header.type);
  slice_quantizer_ = slice.header.quantizer;
  quantizer_ = slice.header.quantizer;
  least_quantizer_ = -6 * static_cast<int32_t>(slice.sequence.luma_bits - 8);
}

bool H264Model::Bit(bool value, uint32_t kind, uint32_t set,
                    Contexts contexts) {
  std::array<uint32_t, MixingCoder::kMostContexts> all;
  size_t count = 0;
  for (uint32_t context : contexts) all[count++] = context * 4 + slice_type_;
  return coder_.Bit(value, kind, set, std::span(all).first(count));
}

H264Model::Rows H264Model::RowsOf(uint32_t kind, uint32_t which,
                                  Contexts contexts) {
  Rows rows;
  for (uint32_t context : contexts) {
    rows.at[rows.count] =
        RowOf(kind, static_cast<uint32_t>(rows.count), context * 256 + which);
    ++rows.count;
  }
  return rows;
}

uint32_t H264Model::RowOf(uint32_t kind, uint32_t place, uint32_t context) {
  return coder_.Row(kind, place, context * 4 + slice_type_);
}

bool H264Model::BitIn(const Rows &rows, uint32_t cell, bool value,
                      uint32_t kind, uint32_t set) {
  std::array<uint32_t, MixingCoder::kMostContexts> cells;
  for (size_t i = 0; i < cells.size(); ++i) cells[i] = rows.at[i] + cell;
  return coder_.BitAt(value, kind, set, std::span(cells).first(rows.count));
}

uint32_t H264Model::Unary(uint32_t value, uint32_t most, uint32_t kind,
                          uint32_t set, Contexts contexts) {
  Rows rows;
  for (uint32_t i = 0; i < most; ++i) {
    uint32_t cell = i % MixingCoder::kRow;
    if (cell == 0) rows = RowsOf(kind, i, contexts);
    if (!BitIn(rows, cell, value > i, kind, set)) return i;
  }
  return most;
}

uint32_t H264Model::Tree(uint32_t value, uint32_t bits, uint32_t kind,
                         uint32_t set, Contexts contexts) {
  Rows rows;
  // The bits so far, behind a 1; and only those of this row, which has all that
  // may follow in 4 bits.
  uint32_t node = 1;
  uint32_t cell = 1;
  for (uint32_t i = 0; i < bits; ++i) {
    if (i % 4 == 0) {
      rows = RowsOf(kind, node, contexts);
      cell = 1;
    }
    bool bit = BitIn(rows, cell, (value >> (bits - 1 - i) & 1) != 0, kind, set);
    node = node * 2 + (bit ? 1 : 0);
    cell = cell * 2 + (bit ? 1 : 0);
  }
  return node - (1U << bits);
}

bool H264Model::Skipped(const H264Place &place, uint32_t near, bool value) {
  history_.Enter(place, quantizer_);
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
  value = Bit(value, kSkipped, near,
              {All(near), All(left, above), All(near, corners),
               All(H264History::TypeOf(history_.earlier()), near),
               All(left, above, H264History::TypeOf(right)),
               All(coded, near, corners), 0});
  if (value) history_.now().macroblock.type = kH264Skipped;
  if (sees_) decoder_.Skipped(place, near, value);
  return value;
}

bool H264Model::EndOfSlice(const H264Place &place, bool value) {
  // The walk is done with it.
  history_.now().macroblock = *place.now;
  // Most slices end with the picture, and others often with a row.
  bool is_last = place.macroblock + 1 == history_.size();
  bool ends_row = (place.macroblock + 1) % history_.width() == 0;
  uint32_t set = is_last ? 2 : ends_row ? 1 : 0;
  value = Bit(value, kEnd, set, {set});
  if (sees_) decoder_.EndOfSlice(place, value);
  ++macroblocks_;
  return value;
}

uint8_t H264Model::Padding(uint8_t value) {
  return static_cast<uint8_t>(Tree(value, 8, kPadding, 0, {0}));
}

void H264Model::Samples(std::span<uint8_t> samples) {
  for (uint8_t &sample : samples) {
    sample = static_cast<uint8_t>(coder_.Bits(sample, 8));
  }
  if (sees_) decoder_.Samples(samples);
}

bool H264Model::Transform8x8(const H264Place &place, uint32_t near,
                             bool value) {
  int32_t type = place.now->type;
  int32_t luma = place.now->luma;
  int32_t before = history_.earlier() == nullptr            ? 2
                   : history_.earlier()->macroblock.has_8x8 ? 1
                                                            : 0;
  return Bit(value, kTransform, near,
             {All(near), All(near, type), All(near, luma), All(before, near),
              All(H264History::TypeOf(history_.left()),
                  H264History::TypeOf(history_.above()), near),
              All(type, luma, near), 0});
}

uint8_t H264Model::Type(const H264Place &place, uint32_t near, uint8_t value) {
  // A slice of I does not say what is skipped.
  if (slice_type_ == static_cast<uint32_t>(H264SliceType::kI)) {
    history_.Enter(place, quantizer_);
  }
  int32_t left = H264History::TypeOf(history_.left());
  int32_t above = H264History::TypeOf(history_.above());
  int32_t before = H264History::TypeOf(history_.earlier());
  int32_t coded = history_.earlier() == nullptr
                      ? 0
                      : history_.earlier()->macroblock.luma +
                            16 * history_.earlier()->macroblock.chroma;
  value = static_cast<uint8_t>(Tree(
      value, 6, kType, near,
      {All(near), All(left, above), All(left, 1), All(above, 2), All(before, 3),
       All(left, above, H264History::TypeOf(history_.At(1, -1))),
       All(coded, before), 0}));
  if (sees_) decoder_.Type(place, near, value);
  return value;
}

uint8_t H264Model::QuarterType(const H264Place &place, uint8_t value) {
  uint32_t at = place.block;
  auto type_of = [&](uint32_t quarter) {
    return at > quarter ? int32_t{history_.now().quarter_types[quarter]} : 20;
  };
  int32_t last = at == 0 ? 20 : history_.now().quarter_types[at - 1];
  value = static_cast<uint8_t>(
      Tree(value, 4, kQuarterType, at,
           {All(at), All(last), All(at, type_of(0), type_of(1), type_of(2)),
            All(H264History::TypeOf(history_.left()),
                H264History::TypeOf(history_.above())),
            0}));
  history_.now().quarter_types[at] = value;
  if (sees_) decoder_.QuarterType(place, value);
  return value;
}

uint32_t H264Model::Reference(const H264Place &place, uint32_t near,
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
       All(left, above, type, list), All(first, quarter, list, 4), 0});
}

int32_t H264Model::Motion(const H264Place &place, uint32_t coordinate,
                          uint32_t near, int32_t value) {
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
  int32_t reference =
      place.now->references[list][place.row / 2 * 2 + place.column / 2];
  int32_t l = Rough(left);
  int32_t a = Rough(above);
  int32_t h = Rough(horizontal);

  // How many bits its size has, those below the first, and its sign.
  uint32_t magnitude = Magnitude(value);
  uint32_t bits = Unary(
      static_cast<uint32_t>(std::bit_width(magnitude)), 16,
      kMotionSize + coordinate, static_cast<uint32_t>(std::min(sum, 7)),
      {All(sum, near), All(sum, h, 1), All(l, a), All(size, sum, 2),
       All(reference, sum, list, 3), All(Rough(before), sum, 4),
       All(Rough(other_list), list, sum, 5), All(l, a, h, size),
       All(type, sum, 6), All(Rough(corner), sum, h, 7), All(h, size, 8), 0});
  if (bits == 0) {
    if (coordinate == 0) horizontal_ = 0;
    if (sees_) decoder_.Motion(place, coordinate, near, 0);
    return 0;
  }
  uint32_t result = 1;
  for (uint32_t i = bits - 1; i > 0; --i) {
    bool bit = (magnitude >> (i - 1) & 1) != 0;
    if (i + 2 >= bits) {
      bit = Bit(bit, kMotionBits, bits,
                {All(bits, result), All(bits, result, sum),
                 All(bits, result, l, a), 0});
    } else {
      bit = coder_.PlainBit(bit);
    }
    result = result * 2 + (bit ? 1 : 0);
  }
  int32_t left_sign = RoughWithSign(left);
  int32_t above_sign = RoughWithSign(above);
  bool is_negative = Bit(
      value < 0, kMotionSign + coordinate, 0,
      {All(left_sign, above_sign), All(RoughWithSign(horizontal), 1),
       All(RoughWithSign(other_list), list, 2), All(RoughWithSign(before), 3),
       All(left_sign, above_sign, RoughWithSign(horizontal))});
  int32_t moved = is_negative ? -static_cast<int32_t>(result)
                              : static_cast<int32_t>(result);
  if (coordinate == 0) horizontal_ = moved;
  if (sees_) decoder_.Motion(place, coordinate, near, moved);
  return moved;
}

int8_t H264Model::IntraMode(const H264Place &place, int8_t value) {
  uint32_t block = place.block;
  uint32_t column = kH264Columns[block];
  uint32_t row = kH264Rows[block];
  int32_t left = column > 0 ? history_.ModeOf(&history_.now(), column - 1, row)
                            : history_.ModeOf(history_.left(), 3, row);
  int32_t above = row > 0 ? history_.ModeOf(&history_.now(), column, row - 1)
                          : history_.ModeOf(history_.above(), column, 3);
  int32_t last = block == 0 ? 20 : history_.now().modes[block - 1];
  uint32_t is_8x8 = place.now->has_8x8 ? 1 : 0;
  uint32_t mode = Tree(
      static_cast<uint32_t>(value + 1), 4, kMode, is_8x8,
      {All(is_8x8), All(left, above, is_8x8), All(left, is_8x8, 1),
       All(above, is_8x8, 2), All(block, is_8x8, 3), All(last, is_8x8, 4), 0});
  value = static_cast<int8_t>(static_cast<int32_t>(mode) - 1);
  std::ranges::fill(std::span(history_.now().modes)
                        .subspan(block, place.now->has_8x8 ? 4 : 1),
                    value);
  if (sees_) decoder_.IntraMode(place, value);
  return value;
}

uint8_t H264Model::ChromaMode(const H264Place &place, uint32_t near,
                              uint8_t value) {
  auto of = [](const H264Macroblock *macroblock) {
    return macroblock == nullptr ? 5 : int32_t{macroblock->chroma_mode};
  };
  int32_t type = place.now->type;
  int32_t mode = type == kH264Intra ? history_.now().modes[0] : type;
  return static_cast<uint8_t>(
      Tree(value, 2, kChromaMode, near,
           {All(near), All(of(place.left), of(place.above)), All(type, 1),
            All(mode, 2), All(mode, near), 0}));
}

bool H264Model::HasLuma(const H264Place &place, uint32_t near, bool value) {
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
  return Bit(
      value, kHasLuma, near + (now.is_intra() ? 4 : 0),
      {All(near, type), All(near, quarter, luma, 1),
       All(luma_of(place.left), luma_of(place.above), quarter, luma),
       All(before, quarter, near, 2),
       All(blocks_of(history_.left()) / 2, blocks_of(history_.above()) / 2,
           quarter, luma, 3),
       All(blocks_of(history_.earlier()) / 2, near, 4),
       All(type, quarter, near, luma),
       All(now.references[0][quarter], now.references[1][quarter], near, 5),
       All(motion_of(0), motion_of(1), near, 6), 0});
}

uint8_t H264Model::HasChroma(const H264Place &place, uint32_t near,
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
             All(now.type, near, near_all, 1), All(before, near, near_all, 2),
             All(of(history_.left()), of(history_.above()),
                 of(history_.At(1, -1)), std::popcount(now.luma)),
             All(before, luma, now.is_intra() ? 1 : 0, 3), 0}));
}

int32_t H264Model::QuantizerChange(const H264Place &place, bool after_change,
                                   int32_t value) {
  auto of = [&](const H264Seen *seen) {
    return seen == nullptr ? 100 : seen->quantizer - quantizer_;
  };
  const H264Macroblock &now = *place.now;
  int32_t changed = quantizer_ - slice_quantizer_;
  int32_t left = of(history_.left());
  int32_t above = of(history_.above());
  int32_t before = of(history_.earlier());
  uint32_t after = after_change ? 1 : 0;
  // 1, -1, 2, -2 and so on.
  uint32_t code =
      Unary(value > 0 ? 2 * Magnitude(value) - 1 : 2 * Magnitude(value), 200,
            kQuantizer, after,
            {All(after), All(changed, 1), All(left, above, 2), All(above, 3),
             All(before, 4), All(now.type, after, 5),
             All(std::popcount(now.luma), now.chroma, after, 6),
             All(above, before, 7),
             All(changed, after, now.is_intra() ? 1 : 0, 8), 0});
  auto half = static_cast<int32_t>(code / 2);
  value = code % 2 == 1 ? half + 1 : -half;
  // It goes round (7.4.5).
  int32_t range = 52 - least_quantizer_;
  quantizer_ = (quantizer_ + value - least_quantizer_ + 4 * range) % range +
               least_quantizer_;
  history_.now().quantizer = quantizer_;
  if (sees_) decoder_.QuantizerChange(place, after_change, value);
  return value;
}

bool H264Model::Coefficients(const H264Place &place, H264Block kind, uint32_t,
                             uint32_t rows, std::span<int32_t> values) {
  const H264Macroblock &now = *place.now;
  auto number = static_cast<uint32_t>(kind);
  uint32_t block = place.block;
  auto plane = static_cast<int32_t>(place.plane);
  size_t size = values.size();
  bool is_8x8 = kind == H264Block::kLuma8x8;
  bool is_chroma_dc = kind == H264Block::kChromaDc;
  bool is_dc = is_chroma_dc || kind == H264Block::kLumaDc;
  H264History::Neighbours near = history_.NeighboursOf(place, kind, rows, size);
  int32_t left = near.left.count;
  int32_t above = near.above.count;

  // Every context has the kind of block and of macroblock.
  int32_t kinds =
      static_cast<int32_t>(number) * 4 + (!now.is_intra()          ? 0
                                          : now.type == kH264Intra ? 1
                                                                   : 2);
  int32_t type = now.type;
  int32_t quantizer = (quantizer_ + 128) / 2;
  int32_t count_near = 15;
  if (is_8x8) {
    if (left >= 0 || above >= 0) {
      count_near = Rough(std::max(left, 0) + std::max(above, 0));
    }
  } else if (left >= 0 || above >= 0) {
    count_near = left < 0 ? above : above < 0 ? left : (left + above + 1) / 2;
    count_near = std::min(count_near, 15);
  }
  auto set_near = static_cast<uint32_t>(count_near);
  int32_t motion =
      std::min(Rough(now.motion[0][0][0]) + Rough(now.motion[0][0][1]), 6);
  // How many blocks before this one have coefficients.
  int32_t blocks = 0;
  if (!is_dc) {
    for (uint32_t i = 0; i < block; ++i) {
      uint32_t at = plane == 0 ? kH264Rows[i] * 4U + kH264Columns[i] : i;
      blocks += now.has_ac[place.plane] >> at & 1;
    }
  }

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
  if (!is_8x8) {
    int32_t luma_blocks = plane == 0 ? -1 : std::popcount(now.has_ac[0]) / 4;
    has_any =
        Bit(has_any, kHasAny + number, set_near,
            {All(kinds, count_near), All(kinds, left, above, 1),
             All(kinds, near.before.count, count_near, 2),
             All(kinds, quantizer, count_near, 3), All(kinds, blocks, block, 4),
             All(kinds, near.other.count, count_near, luma_blocks),
             All(kinds, type, count_near, 5), All(kinds, motion, count_near, 6),
             All(kinds, blocks, count_near, now.luma), All(kinds, 7),
             All(kinds, type, blocks, 8), 0});
    if (!has_any) return false;
  }

  auto last_of = [](const H264History::Neighbour &one) {
    return LastOf(one.levels);
  };
  int32_t last_left = last_of(near.left);
  int32_t last_above = last_of(near.above);
  int32_t step = is_8x8 ? 3 : 0;
  uint32_t bits = size > 16 ? 6 : size > 8 ? 4 : size > 4 ? 3 : 2;
  last =
      Tree(last, bits, kLast + number, set_near,
           {All(kinds, count_near),
            All(kinds, last_left >> step, last_above >> step),
            All(kinds, std::max(last_left, last_above) >> (is_8x8 ? 1 : 0), 1),
            All(kinds, last_of(near.before) >> (is_8x8 ? 2 : 0), count_near, 2),
            All(kinds, quantizer, count_near, 3),
            All(kinds, last_of(near.other), count_near, 4), All(kinds, type, 5),
            All(kinds, block, plane, 6), All(kinds, blocks, count_near, 7),
            All(kinds, 8), All(kinds, motion, quantizer, 9), 0});
  // A block of 15 has no 16th.
  last = std::min(last, static_cast<uint32_t>(size - 1));

  // Those that are already known, from the last to the first: by where they
  // stand, how many, how many above 1, and their sum.
  std::array<std::array<int32_t, 10>, 10> levels = {};
  int32_t known = 0;
  int32_t part_of_rows = -1;
  std::array<uint32_t, 4> rows_of_part = {};
  int32_t large = 0;
  int32_t sum = 0;
  size_t skipped = kind == H264Block::kLumaAc || kind == H264Block::kChromaAc;
  std::array<bool, 64> is_negative = {};
  for (size_t i = last + 1; i-- > 0;) {
    Spot spot;
    if (!is_chroma_dc) {
      spot = is_8x8 ? kScan8x8[i] : kScan4x4[i + skipped];
    }
    size_t x = spot.column;
    size_t y = spot.row;
    int32_t next = std::min(levels[y][x + 1] + levels[y + 1][x], 15);
    int32_t beyond = std::min(
        levels[y][x + 2] + levels[y + 2][x] + levels[y + 1][x + 1], 15);
    if (is_chroma_dc) {
      next = std::min(sum, 15);
      beyond = 0;
    }
    int32_t both = next + beyond;
    auto at = static_cast<int32_t>(is_chroma_dc ? i / (rows / 2) : i);
    int32_t spot_kind = kinds * 64 + at;
    int32_t level_left = LevelAt(near.left.levels, i);
    int32_t level_above = LevelAt(near.above.levels, i);
    int32_t level_before = LevelAt(near.before.levels, i);
    int32_t level_other = LevelAt(near.other.levels, i);
    int32_t around =
        Rough(SumAround(near.left.levels, i) + SumAround(near.above.levels, i));
    int32_t around_before = Rough(SumAround(near.before.levels, i));
    int32_t some = std::min(known, 7);
    int32_t mean = known == 0 ? 0 : Rough(sum * 2 / known);
    auto set = static_cast<uint32_t>(std::min(next + (beyond + 1) / 2, 15));
    int32_t &value = values[i];
    uint32_t in_row = static_cast<uint32_t>(at) % MixingCoder::kRow;
    int32_t part = kinds * 4 + at / static_cast<int32_t>(MixingCoder::kRow);
    // The last is not 0.
    if (i != last) {
      uint32_t bit_kind = kNotZero + number;
      auto row_of = [&](uint32_t which, uint32_t context) {
        return RowOf(bit_kind, which, context);
      };
      if (part != part_of_rows) {
        // These stay for all that are in a row.
        part_of_rows = part;
        rows_of_part = {row_of(0, All(part)), row_of(4, All(part, quantizer)),
                        row_of(5, All(part, last)),
                        row_of(11, All(part, plane, type))};
      }
      int32_t few = std::min(both, 6);
      auto to_last = static_cast<uint32_t>(last - i);
      std::array<uint32_t, 12> cells = {
          rows_of_part[0] + in_row,
          row_of(1, All(kinds, next, beyond)) + static_cast<uint32_t>(x + y),
          row_of(2, All(part, level_left, level_above)) + in_row,
          row_of(3, All(part, level_other, std::min(next, 3))) + in_row,
          rows_of_part[1] + in_row,
          rows_of_part[2] + in_row,
          row_of(6, All(part, large, some)) + in_row,
          row_of(7, All(part, few)) + in_row,
          row_of(8, All(kinds, around)) + static_cast<uint32_t>(few),
          row_of(9, All(kinds, to_last / MixingCoder::kRow)) +
              to_last % MixingCoder::kRow,
          row_of(10, All(part, around_before, around)) + in_row,
          rows_of_part[3] + in_row};
      if (!coder_.BitAt(value != 0, bit_kind, set, cells)) continue;
    }

    int32_t magnitude = static_cast<int32_t>(
        std::min<uint32_t>(Magnitude(value), kH264MostCoefficient));
    int32_t level = 1;
    Rows of_levels = RowsOf(
        kAboveOne + number, 0,
        {All(spot_kind), All(kinds, next, beyond), All(kinds, mean, some, 1),
         All(spot_kind, std::min(level_left + level_above, 8), 2),
         All(kinds, around, next, 3), All(kinds, level_before, level_other, 4),
         All(spot_kind, quantizer, 5), All(kinds, large, some, 6),
         All(kinds, count_near, mean, 7), All(kinds, both, 8), All(kinds, 9),
         All(spot_kind, around_before, 10)});
    while (level < kLongFrom) {
      uint32_t which = level == 1   ? kAboveOne
                       : level == 2 ? kAboveTwo
                                    : kAboveMore;
      if (!BitIn(of_levels, static_cast<uint32_t>(level), magnitude > level,
                 which + number, set)) {
        break;
      }
      ++level;
    }
    if (level == kLongFrom) {
      // One more than what is above it, as how many bits it has, and those.
      uint32_t rest = static_cast<uint32_t>(magnitude - kLongFrom) + 1;
      uint32_t length =
          Unary(static_cast<uint32_t>(std::bit_width(rest)) - 1, 25, kLongLevel,
                number, {All(kinds), All(mean, 1)});
      rest = 1U << length | coder_.Bits(rest, length);
      level += static_cast<int32_t>(rest - 1);
    }
    if (sees_) {
      // It is coded after all sizes.
      is_negative[i] = value < 0;
      value = level;
    } else {
      value = coder_.PlainBit(value < 0) ? -level : level;
    }
    ++known;
    large += level > 1 ? 1 : 0;
    sum += std::min(level, 255);
    levels[y][x] = std::min(level, 15);
  }

  if (sees_) {
    for (size_t i = 0; i <= last; ++i) {
      if (is_negative[i]) values[i] = -values[i];
    }
    Signs(place, kind, kinds, values.first(last + 1));
    decoder_.Coefficients(place, kind, 0, rows, values);
  }
  history_.Keep(place, kind, values);
  return true;
}

void H264Model::Signs(const H264Place &place, H264Block kind, int32_t kinds,
                      std::span<int32_t> values) {
  bool is_seen = signs_.BeginBlock(place, kind);
  auto number = static_cast<uint32_t>(kind);
  if (!is_seen) {
    for (int32_t &value : values) {
      if (value != 0 && coder_.PlainBit(value < 0)) {
        value = -static_cast<int32_t>(Magnitude(value));
      }
    }
    return;
  }
  bool is_8x8 = kind == H264Block::kLuma8x8;
  size_t skipped = kind == H264Block::kLumaAc || kind == H264Block::kChromaAc;
  int32_t uneven = SizeOfFit(signs_.unevenness());
  int32_t some = 0;
  int32_t quantizer = (quantizer_ + 128) / 2;
  for (size_t i = 0; i < values.size(); ++i) {
    int32_t &value = values[i];
    if (value == 0) continue;
    Spot spot;
    if (kind == H264Block::kChromaDc) {
      spot.column = static_cast<uint8_t>(i % 2);
      spot.row = static_cast<uint8_t>(i / 2);
    } else {
      spot = is_8x8 ? kScan8x8[i] : kScan4x4[i + skipped];
    }
    auto level = static_cast<int32_t>(Magnitude(value));
    H264Signs::Fit fit =
        signs_.Of(spot.column, spot.row, std::min(level, 4096));
    int32_t first = fit.above[0] + fit.left[0];
    int32_t second = fit.above[1] + fit.left[1];
    // What is coded is whether it is not as expected.
    bool expects = first < 0;
    auto with_sign = [&](int32_t one) {
      return one == 0               ? 32
             : (one < 0) == expects ? 32 + SizeOfFit(one)
                                    : 32 - SizeOfFit(one);
    };
    int32_t size = SizeOfFit(first);
    int32_t spot_kind = kinds * 64 + static_cast<int32_t>(i);
    int32_t above = with_sign(fit.above[0]);
    int32_t left = with_sign(fit.left[0]);
    int32_t other = with_sign(second);
    bool is_other = Bit(
        (value < 0) != expects, kSign + number, static_cast<uint32_t>(size / 2),
        {All(size, kinds), All(above, left), All(size, other, 1),
         All(other, kinds, 2), All(size, spot_kind, 3), All(size, uneven, 4),
         All(size, quantizer, 5),
         All(size, std::min(level, 3), std::min(some, 7), 6),
         All(above, spot_kind, 7), All(left, spot_kind, 8),
         All(with_sign(fit.above[1]), with_sign(fit.left[1]), 9),
         All(size, uneven, other)});
    value = is_other != expects ? -level : level;
    signs_.Learn(spot.column, spot.row, value);
    ++some;
  }
}

}  // namespace refold
