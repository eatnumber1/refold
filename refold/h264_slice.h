// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The macroblocks of a slice, element by element (ITU-T H.264, 7.3.4
// and 7.3.5).
//
// H264Walk takes each element from one side and gives it to another. Which
// element comes next, and with which context, depends only on those before it
// and on the headers. So one walk reads a stream into something else, and that
// back into the stream.
#ifndef REFOLD_H264_SLICE_H_
#define REFOLD_H264_SLICE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "refold/h264_headers.h"
#include "refold/h264_syntax.h"

namespace refold {

// What later macroblocks need to know of one. Its 4x4 blocks are numbered from
// left to right and from top to bottom, and its quarters too.
struct H264Macroblock {
  uint8_t type = 0;
  bool has_8x8 = false;
  bool changes_quantizer = false;
  uint8_t chroma_mode = 0;
  // A bit for each quarter whose luma has coefficients.
  uint8_t luma = 0;
  // 0 for none, 1 for only DC coefficients, 2 for all.
  uint8_t chroma = 0;
  // Which of luma and the two chroma planes have DC coefficients of their own.
  std::array<bool, 3> has_dc = {};
  // Which blocks have others, of luma and of each chroma plane.
  std::array<uint16_t, 3> has_ac = {};
  // For both lists, by quarter: -1 for none, and also for one that follows
  // from other macroblocks.
  std::array<std::array<int8_t, 4>, 2> references = {
      {{-1, -1, -1, -1}, {-1, -1, -1, -1}}};
  // For both lists and by block, x and y as they are coded.
  std::array<std::array<std::array<int16_t, 2>, 16>, 2> motion = {};

  bool is_intra() const { return type >= kH264Intra && type < kH264Skipped; }
  // One mode for all of its luma, whose DC coefficients are a block.
  bool is_whole_intra() const {
    return type > kH264Intra && type < kH264Samples;
  }
};

// The place of each 4x4 block in the order of coding, and the other way.
inline constexpr std::array<uint8_t, 16> kH264Columns = {
    0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
inline constexpr std::array<uint8_t, 16> kH264Rows = {0, 0, 1, 1, 0, 0, 1, 1,
                                                      2, 2, 3, 3, 2, 2, 3, 3};
inline constexpr std::array<uint8_t, 16> kH264Blocks = {
    0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};

// Where an element stands, for a side that foresees it.
struct H264Place {
  // The number of the macroblock in the picture.
  size_t macroblock = 0;
  // What is known of it so far, and those to the left and above, or nullptr.
  const H264Macroblock *now = nullptr;
  const H264Macroblock *left = nullptr;
  const H264Macroblock *above = nullptr;
  // Of a mode or coefficients: which 4x4 block, in the order of coding. Of a
  // quarter's type or luma: which quarter.
  uint32_t block = 0;
  // Of coefficients: 0 for luma, 1 and 2 for chroma.
  uint32_t plane = 0;
  // Of a reference or a motion vector: which list, and which of the 4x4 blocks
  // have it.
  uint32_t list = 0;
  uint32_t column = 0;
  uint32_t row = 0;
  uint32_t columns = 4;
  uint32_t rows = 4;
};

// Whether H264Walk knows this kind of slice. It does not know fields or 4:4:4.
inline bool CanWalkH264Slice(const H264ParameterSets::Slice &slice) {
  return slice.sequence.chroma != 3 && !slice.header.is_field &&
         !slice.sequence.has_field_pairs;
}

// Whether a side has the method Levels() of H264Syntax. Others have instead
// Coefficients(), which gives or gets all of a block in scanning order, also
// those that are 0, and says whether any is not.
template <class Side>
concept TakesH264Levels =
    requires(Side &side, const H264Place &place, H264Levels &levels) {
      side.Levels(place, H264Block::kLumaDc, 0, 0, levels);
    };

template <class In, class Out>
class H264Walk {
 public:
  // All must outlive this. CanWalkH264Slice(slice) must be true.
  H264Walk(const H264ParameterSets::Slice &slice, In &in, Out &out)
      : slice_(slice), in_(in), out_(out), width_(slice.sequence.width) {}

  // False if the elements that `in` gives are none that a stream may have, or
  // if it has no more. It may give any: `out` gets none that a stream may not
  // have.
  bool Run();
  // How many macroblocks it went over.
  size_t macroblocks() const { return macroblocks_.size(); }

 private:
  // How a macroblock or a quarter of one is divided for motion.
  enum class Shape : uint8_t { kWhole, kRows, kColumns, kQuarters };
  struct Parts {
    Shape shape = Shape::kWhole;
    // The lists that each uses: a bit for each.
    std::array<uint8_t, 4> lists = {};
    std::array<Shape, 4> quarters = {};
    // None is smaller than 8x8 or may turn out to be.
    bool are_large = true;
    // All refer to the first picture, and none says so.
    bool only_first = false;
  };

  template <class Value, class Element>
  Value Pass(Element element) {
    Value value = element(in_, Value{});
    element(out_, value);
    return value;
  }
  // One that is from `least` to `most`. Another makes the walk stop after this
  // macroblock.
  template <class Value, class Element>
  Value Pass(Value least, Value most, Element element) {
    Value value = Within(least, most, element(in_, Value{}));
    element(out_, value);
    return value;
  }
  template <class Value>
  Value Within(Value least, Value most, Value value) {
    if (value >= least && value <= most) return value;
    is_valid_ = false;
    return least;
  }

  static uint32_t Near(bool left, bool above) {
    return (left ? 1U : 0U) + (above ? 2U : 0U);
  }
  // Those of a macroblock that is not there are like `none`.
  template <class Test>
  uint32_t NearBoth(Test test, bool none = false) const {
    return Near(left_ == nullptr ? none : test(*left_),
                above_ == nullptr ? none : test(*above_));
  }
  template <class Test>
  uint32_t CountNear(Test test) const {
    return (left_ != nullptr && test(*left_) ? 1U : 0U) +
           (above_ != nullptr && test(*above_) ? 1U : 0U);
  }

  bool Macroblock();
  void Padding() {
    uint8_t value = in_.Padding(0);
    if (out_.Padding(value) != value) is_valid_ = false;
  }
  void Samples();
  void Transform8x8();
  void Modes();
  Parts ReadParts();
  void Motion(const Parts &parts);
  void Vector(size_t list, uint32_t column, uint32_t row, uint32_t columns,
              uint32_t rows);
  void HasCoefficients(bool may_have_8x8);
  void Residual();
  // Whether block `block` of 4 in a row, of `rows` rows of `columns`, has
  // coefficients to its left and above it.
  uint32_t NearBlocks(size_t plane, uint32_t column, uint32_t row,
                      uint32_t columns, uint32_t rows) const;
  // Whether there are any.
  bool Coefficients(H264Block kind, uint32_t near);
  // To or from one side. One that gives them gets none.
  template <class Side>
  void PassLevels(Side &side, H264Block kind, uint32_t near,
                  H264Levels &levels);

  uint32_t chroma_rows() const { return slice_.sequence.chroma == 2 ? 4 : 2; }

  const H264ParameterSets::Slice &slice_;
  In &in_;
  Out &out_;
  uint32_t width_;
  // Those of the slice up to `now_`: a few bytes may say that the picture is
  // large.
  std::vector<H264Macroblock> macroblocks_;
  H264Macroblock *now_ = nullptr;
  const H264Macroblock *left_ = nullptr;
  const H264Macroblock *above_ = nullptr;
  H264Place place_;
  std::vector<uint8_t> samples_;
  bool changed_quantizer_ = false;
  bool is_valid_ = true;
};

template <class In, class Out>
H264Walk(const H264ParameterSets::Slice &, In &, Out &) -> H264Walk<In, Out>;

template <class In, class Out>
bool H264Walk<In, Out>::Run() {
  bool is_i = slice_.header.type == H264SliceType::kI;
  size_t first = slice_.header.first_macroblock;
  size_t end = size_t{width_} * slice_.sequence.frame_height();
  for (size_t at = first; at < end; ++at) {
    now_ = &macroblocks_.emplace_back();
    size_t before = at - first;
    left_ = at % width_ > 0 && before > 0 ? &macroblocks_[before - 1] : nullptr;
    above_ = before >= width_ ? &macroblocks_[before - width_] : nullptr;
    place_ = {.macroblock = at, .now = now_, .left = left_, .above = above_};
    bool is_skipped = false;
    if (!is_i) {
      uint32_t near = CountNear([](const H264Macroblock &other) {
        return other.type != kH264Skipped;
      });
      is_skipped = Pass<bool>([&](auto &side, bool value) {
        return side.Skipped(place_, near, value);
      });
    }
    if (is_skipped) {
      now_->type = kH264Skipped;
    } else if (!Macroblock()) {
      return false;
    }
    changed_quantizer_ = now_->changes_quantizer;
    if (!is_valid_ || !in_.ok()) return false;
    if (Pass<bool>([&](auto &side, bool value) {
          return side.EndOfSlice(place_, value);
        })) {
      Padding();
      return is_valid_;
    }
  }
  return false;
}

template <class In, class Out>
bool H264Walk<In, Out>::Macroblock() {
  uint32_t near = 0;
  if (slice_.header.type == H264SliceType::kI) {
    near = CountNear(
        [](const H264Macroblock &other) { return other.type != kH264Intra; });
  } else if (slice_.header.type == H264SliceType::kB) {
    near = CountNear([](const H264Macroblock &other) {
      return other.type != kH264Skipped && other.type != 0;
    });
  }
  uint8_t type = in_.Type(place_, near, 0);
  bool is_intra = type >= kH264Intra && type <= kH264Samples;
  uint8_t most = slice_.header.type == H264SliceType::kB   ? 22
                 : slice_.header.type == H264SliceType::kP ? 3
                                                           : 0;
  bool is_i = slice_.header.type == H264SliceType::kI;
  if (!is_intra && (is_i || type > most)) return false;
  now_->type = out_.Type(place_, near, type);
  if (now_->type == kH264Samples) {
    Samples();
    return true;
  }
  bool may_have_8x8 = slice_.parameters.has_8x8;
  if (now_->is_intra()) {
    if (!now_->is_whole_intra() && may_have_8x8) Transform8x8();
    Modes();
    may_have_8x8 = false;
  } else {
    Parts parts = ReadParts();
    Motion(parts);
    may_have_8x8 = may_have_8x8 && parts.are_large;
  }
  HasCoefficients(may_have_8x8);
  if (now_->luma == 0 && now_->chroma == 0 && !now_->is_whole_intra()) {
    return true;
  }
  now_->changes_quantizer =
      Pass<int32_t>(-100, 100, [&](auto &side, int32_t value) {
        return side.QuantizerChange(place_, changed_quantizer_, value);
      }) != 0;
  Residual();
  return true;
}

template <class In, class Out>
void H264Walk<In, Out>::Samples() {
  static constexpr std::array<size_t, 3> kChromaSamples = {0, 128, 256};
  const H264Sequence &sequence = slice_.sequence;
  size_t chroma = kChromaSamples[sequence.chroma];
  samples_.resize(
      (256 * sequence.luma_bits + chroma * sequence.chroma_bits) / 8);
  Padding();
  in_.Samples(samples_);
  out_.Samples(samples_);
  now_->luma = 15;
  now_->chroma = 2;
  now_->has_dc = {true, true, true};
  now_->has_ac = {0xFFFF, 0xFFFF, 0xFFFF};
}

template <class In, class Out>
void H264Walk<In, Out>::Transform8x8() {
  uint32_t near =
      CountNear([](const H264Macroblock &other) { return other.has_8x8; });
  now_->has_8x8 = Pass<bool>([&](auto &side, bool value) {
    return side.Transform8x8(place_, near, value);
  });
}

template <class In, class Out>
void H264Walk<In, Out>::Modes() {
  if (!now_->is_whole_intra()) {
    for (uint32_t i = 0; i < 16; i += now_->has_8x8 ? 4 : 1) {
      place_.block = i;
      Pass<int8_t>(-1, 7, [&](auto &side, int8_t value) {
        return side.IntraMode(place_, value);
      });
    }
  }
  if (slice_.sequence.chroma == 0) return;
  uint32_t near = CountNear(
      [](const H264Macroblock &other) { return other.chroma_mode != 0; });
  now_->chroma_mode = Pass<uint8_t>(0, 3, [&](auto &side, uint8_t value) {
    return side.ChromaMode(place_, near, value);
  });
}

template <class In, class Out>
auto H264Walk<In, Out>::ReadParts() -> Parts {
  // Of the types 1 to 21 of B: the shape, and the lists of its parts.
  static constexpr std::array<std::array<uint8_t, 3>, 22> kTypes = {
      {{0, 0, 0}, {0, 1, 0}, {0, 2, 0}, {0, 3, 0}, {1, 1, 1}, {2, 1, 1},
       {1, 2, 2}, {2, 2, 2}, {1, 1, 2}, {2, 1, 2}, {1, 2, 1}, {2, 2, 1},
       {1, 1, 3}, {2, 1, 3}, {1, 2, 3}, {2, 2, 3}, {1, 3, 1}, {2, 3, 1},
       {1, 3, 2}, {2, 3, 2}, {1, 3, 3}, {2, 3, 3}}};
  // Of the types of its quarters: the shape and the lists.
  static constexpr std::array<std::array<uint8_t, 2>, 13> kQuarterTypes = {
      {{0, 0},
       {0, 1},
       {0, 2},
       {0, 3},
       {1, 1},
       {2, 1},
       {1, 2},
       {2, 2},
       {1, 3},
       {2, 3},
       {3, 1},
       {3, 2},
       {3, 3}}};
  bool is_b = slice_.header.type == H264SliceType::kB;
  uint8_t type = now_->type;
  Parts parts;
  if (!is_b) {
    parts.shape = static_cast<Shape>(type);
    parts.lists.fill(1);
  } else if (type == 0) {
    // All of it follows from other macroblocks, in blocks that may be 4x4.
    parts.are_large = slice_.sequence.direct_8x8;
    return parts;
  } else if (type < kTypes.size()) {
    parts.shape = static_cast<Shape>(kTypes[type][0]);
    parts.lists = {kTypes[type][1], kTypes[type][2], 0, 0};
  } else {
    parts.shape = Shape::kQuarters;
  }
  if (parts.shape != Shape::kQuarters) return parts;
  if (!is_b && !slice_.parameters.has_cabac) {
    parts.only_first = Pass<bool>([&](auto &side, bool value) {
      return side.OnlyFirst(place_, value);
    });
  }
  for (uint32_t i = 0; i < 4; ++i) {
    place_.block = i;
    uint8_t quarter =
        Pass<uint8_t>(0, is_b ? 12 : 3, [&](auto &side, uint8_t value) {
          return side.QuarterType(place_, value);
        });
    if (is_b) {
      parts.quarters[i] = static_cast<Shape>(kQuarterTypes[quarter][0]);
      parts.lists[i] = kQuarterTypes[quarter][1];
    } else {
      parts.quarters[i] = static_cast<Shape>(quarter);
    }
    bool follows = is_b && quarter == 0;
    if (follows ? !slice_.sequence.direct_8x8
                : parts.quarters[i] != Shape::kWhole) {
      parts.are_large = false;
    }
  }
  return parts;
}

template <class In, class Out>
void H264Walk<In, Out>::Motion(const Parts &parts) {
  static constexpr std::array<size_t, 4> kCounts = {1, 2, 2, 4};
  size_t count = kCounts[static_cast<size_t>(parts.shape)];
  bool are_rows = parts.shape == Shape::kRows;
  // The first quarter of a part, and which part a quarter is of.
  auto first = [&](size_t part) { return are_rows ? 2 * part : part; };
  auto part_of = [&](size_t quarter) {
    switch (parts.shape) {
      case Shape::kWhole:
        return size_t{0};
      case Shape::kRows:
        return quarter / 2;
      case Shape::kColumns:
        return quarter % 2;
      case Shape::kQuarters:
        break;
    }
    return quarter;
  };
  auto uses = [&](size_t part, size_t list) {
    return (parts.lists[part] >> list & 1) != 0;
  };
  for (size_t list = 0; list < 2; ++list) {
    std::array<int8_t, 4> &references = now_->references[list];
    for (size_t i = 0; i < 4; ++i) {
      references[i] = uses(part_of(i), list) ? int8_t{0} : int8_t{-1};
    }
    uint32_t pictures = slice_.header.references[list];
    if (pictures <= 1 || parts.only_first) continue;
    for (size_t part = 0; part < count; ++part) {
      if (!uses(part, list)) continue;
      size_t quarter = first(part);
      auto later = [&](const H264Macroblock *other, size_t place) {
        return other != nullptr && other->references[list][place] > 0;
      };
      uint32_t near = Near(quarter % 2 == 1 ? later(now_, quarter - 1)
                                            : later(left_, quarter + 1),
                           quarter / 2 == 1 ? later(now_, quarter - 2)
                                            : later(above_, quarter + 2));
      place_.list = static_cast<uint32_t>(list);
      place_.column = static_cast<uint32_t>(quarter % 2 * 2);
      place_.row = static_cast<uint32_t>(quarter / 2 * 2);
      auto reference =
          Pass<uint32_t>(0, pictures - 1, [&](auto &side, uint32_t value) {
            return side.Reference(place_, near, value);
          });
      for (size_t i = 0; i < 4; ++i) {
        if (part_of(i) == part) references[i] = static_cast<int8_t>(reference);
      }
    }
  }
  for (size_t list = 0; list < 2; ++list) {
    for (size_t part = 0; part < count; ++part) {
      if (!uses(part, list)) continue;
      auto quarter = static_cast<uint32_t>(first(part));
      bool is_quarter = parts.shape == Shape::kQuarters;
      Shape shape = is_quarter ? parts.quarters[part] : parts.shape;
      uint32_t whole = is_quarter ? 2 : 4;
      bool has_rows = shape == Shape::kRows || shape == Shape::kQuarters;
      bool has_columns = shape == Shape::kColumns || shape == Shape::kQuarters;
      uint32_t rows = has_rows ? whole / 2 : whole;
      uint32_t columns = has_columns ? whole / 2 : whole;
      uint32_t row = quarter / 2 * 2;
      uint32_t column = quarter % 2 * 2;
      // The parts of a macroblock are walked by `part`, those of a quarter
      // here.
      uint32_t end_row = is_quarter ? row + 2 : row + rows;
      uint32_t end_column = is_quarter ? column + 2 : column + columns;
      for (uint32_t y = row; y < end_row; y += rows) {
        for (uint32_t x = column; x < end_column; x += columns) {
          Vector(list, x, y, columns, rows);
        }
      }
    }
  }
}

template <class In, class Out>
void H264Walk<In, Out>::Vector(size_t list, uint32_t column, uint32_t row,
                               uint32_t columns, uint32_t rows) {
  size_t block = size_t{row} * 4 + column;
  place_.list = static_cast<uint32_t>(list);
  place_.column = column;
  place_.row = row;
  place_.columns = columns;
  place_.rows = rows;
  std::array<int16_t, 2> vector = {};
  for (uint32_t coordinate = 0; coordinate < 2; ++coordinate) {
    auto size = [&](const H264Macroblock *other, size_t place) {
      if (other == nullptr) return 0;
      return std::abs(int{other->motion[list][place][coordinate]});
    };
    int sum =
        (column > 0 ? size(now_, block - 1) : size(left_, block + 3)) +
        (row > 0 ? size(now_, block - 4) : size(above_, size_t{column} + 12));
    uint32_t near = sum < 3 ? 0 : sum > 32 ? 2 : 1;
    auto value =
        Pass<int32_t>(INT16_MIN, INT16_MAX, [&](auto &side, int32_t given) {
          return side.Motion(place_, coordinate, near, given);
        });
    vector[coordinate] = static_cast<int16_t>(value);
  }
  for (uint32_t y = row; y < row + rows; ++y) {
    for (uint32_t x = column; x < column + columns; ++x) {
      now_->motion[list][size_t{y} * 4 + x] = vector;
    }
  }
}

template <class In, class Out>
void H264Walk<In, Out>::HasCoefficients(bool may_have_8x8) {
  if (now_->is_whole_intra()) {
    int number = now_->type - kH264Intra - 1;
    now_->luma = number >= 12 ? 15 : 0;
    now_->chroma = static_cast<uint8_t>(number % 12 / 4);
    return;
  }
  for (uint32_t quarter = 0; quarter < 4; ++quarter) {
    place_.block = quarter;
    auto lacks = [](const H264Macroblock *other, uint32_t place) {
      return other != nullptr && (other->luma >> place & 1) == 0;
    };
    uint32_t near = Near(
        quarter % 2 == 1 ? lacks(now_, quarter - 1) : lacks(left_, quarter + 1),
        quarter / 2 == 1 ? lacks(now_, quarter - 2)
                         : lacks(above_, quarter + 2));
    bool has = Pass<bool>([&](auto &side, bool value) {
      return side.HasLuma(place_, near, value);
    });
    if (has) now_->luma |= static_cast<uint8_t>(1U << quarter);
  }
  if (slice_.sequence.chroma != 0) {
    uint32_t near =
        NearBoth([](const H264Macroblock &other) { return other.chroma != 0; });
    uint32_t near_all =
        NearBoth([](const H264Macroblock &other) { return other.chroma == 2; });
    now_->chroma = Pass<uint8_t>(0, 2, [&](auto &side, uint8_t value) {
      return side.HasChroma(place_, near, near_all, value);
    });
  }
  if (now_->luma != 0 && may_have_8x8) Transform8x8();
}

template <class In, class Out>
template <class Side>
void H264Walk<In, Out>::PassLevels(Side &side, H264Block kind, uint32_t near,
                                   H264Levels &levels) {
  if constexpr (TakesH264Levels<Side>) {
    side.Levels(place_, kind, near, chroma_rows(), levels);
  } else {
    std::array<int32_t, H264Levels::kMost> all = {};
    std::span<int32_t> values =
        std::span(all).first(H264SpotsOf(kind, chroma_rows()));
    levels.PutInto(values);
    side.Coefficients(place_, kind, near, chroma_rows(), values);
    levels = {};
    levels.TakeFrom(values);
  }
}

template <class In, class Out>
bool H264Walk<In, Out>::Coefficients(H264Block kind, uint32_t near) {
  H264Levels levels;
  PassLevels(in_, kind, near, levels);
  uint32_t end = H264SpotsOf(kind, chroma_rows());
  for (uint32_t i = 0; i < levels.count; ++i) {
    // Each is before the last one, and is not 0.
    if (levels.spots[i] >= end || levels.sizes[i] - 1 >= kH264MostCoefficient) {
      is_valid_ = false;
      return false;
    }
    end = levels.spots[i];
  }
  // CABAC has no way to say that an 8x8 block has none.
  if (kind == H264Block::kLuma8x8 && levels.count == 0 &&
      slice_.parameters.has_cabac) {
    is_valid_ = false;
    return false;
  }
  PassLevels(out_, kind, near, levels);
  return levels.count > 0;
}

template <class In, class Out>
uint32_t H264Walk<In, Out>::NearBlocks(size_t plane, uint32_t column,
                                       uint32_t row, uint32_t columns,
                                       uint32_t rows) const {
  auto has = [&](const H264Macroblock *other, uint32_t place) {
    if (other == nullptr) return now_->is_intra();
    return (other->has_ac[plane] >> place & 1) != 0;
  };
  uint32_t block = row * columns + column;
  return Near(
      column > 0 ? has(now_, block - 1) : has(left_, block + columns - 1),
      row > 0 ? has(now_, block - columns)
              : has(above_, (rows - 1) * columns + column));
}

template <class In, class Out>
void H264Walk<In, Out>::Residual() {
  auto has_dc = [&](size_t plane) {
    return NearBoth(
        [&](const H264Macroblock &other) { return other.has_dc[plane]; },
        now_->is_intra());
  };
  place_.block = 0;
  place_.plane = 0;
  if (now_->is_whole_intra()) {
    now_->has_dc[0] = Coefficients(H264Block::kLumaDc, has_dc(0));
  }
  for (uint32_t i = 0; i < 16; ++i) {
    if ((now_->luma >> i / 4 & 1) == 0) continue;
    place_.block = i;
    uint32_t column = i / 4 % 2 * 2 + i % 2;
    uint32_t row = i / 8 * 2 + i / 2 % 2;
    if (now_->has_8x8) {
      if (i % 4 != 0) continue;
      if (Coefficients(H264Block::kLuma8x8, 0)) {
        now_->has_ac[0] |= static_cast<uint16_t>(0x33U << (row * 4 + column));
      }
      continue;
    }
    uint32_t near = NearBlocks(0, column, row, 4, 4);
    if (Coefficients(now_->is_whole_intra() ? H264Block::kLumaAc
                                            : H264Block::kLuma4x4,
                     near)) {
      now_->has_ac[0] |= static_cast<uint16_t>(1U << (row * 4 + column));
    }
  }
  if (now_->chroma == 0) return;
  for (uint32_t plane = 1; plane <= 2; ++plane) {
    place_.block = 0;
    place_.plane = plane;
    now_->has_dc[plane] = Coefficients(H264Block::kChromaDc, has_dc(plane));
  }
  if (now_->chroma != 2) return;
  uint32_t rows = chroma_rows();
  for (uint32_t plane = 1; plane <= 2; ++plane) {
    place_.plane = plane;
    for (uint32_t i = 0; i < rows * 2; ++i) {
      place_.block = i;
      uint32_t near = NearBlocks(plane, i % 2, i / 2, 2, rows);
      if (Coefficients(H264Block::kChromaAc, near)) {
        now_->has_ac[plane] |= static_cast<uint16_t>(1U << i);
      }
    }
  }
}

}  // namespace refold

#endif  // REFOLD_H264_SLICE_H_
