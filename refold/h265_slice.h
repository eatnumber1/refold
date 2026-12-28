// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coding trees of a slice segment, element by element (ITU-T H.265,
// 7.3.8).
//
// H265Walk takes each element from one side and gives it to another. Which
// element comes next, and with which context, depends only on those before it
// and on the headers. So one walk reads a stream into something else, and that
// back into the stream.
#ifndef REFOLD_H265_SLICE_H_
#define REFOLD_H265_SLICE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/types/span.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_syntax.h"

namespace refold {

// Where an element stands, for a side that foresees it.
struct H265Place {
  const H265Picture *picture = nullptr;
  uint32_t tree = 0;
  // The coding block, or one that may be split into some: its first sample of
  // luma, the logarithm of how wide it is, and how often it was split.
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t size = 0;
  uint32_t depth = 0;
  bool is_intra = false;
  H265Shape shape = H265Shape::kWhole;
  // Its own, and what follows from the blocks around it.
  int32_t quantizer = 0;
  int32_t foreseen_quantizer = 0;
  // Those of its quarters. They are all the same if it has only one.
  std::array<uint32_t, 4> chroma_modes = {};
};

// A part of a coding block that is predicted from one place.
struct H265Part {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  // Which one of the block.
  uint32_t number = 0;
  // Of a reference or what follows it: which list, those of both lists as far
  // as they are known, or -1, and the motion of both so far.
  uint32_t list = 0;
  std::array<int32_t, 2> references = {-1, -1};
  std::array<std::array<int32_t, 2>, 2> motion = {};
};

// Makes a side out of one that has the coefficients of a block all at once, row
// by row, in Block(place, block, values): one that gives them, with 0 in all
// before, or one that takes them.
template <class Side>
class H265BlockGiver {
 public:
  H265BlockGiver(Side &side, std::span<int32_t, 1024> values)
      : side_(side), values_(values) {}

  void BeginBlock(const H265Place &place, H265Block &block) {
    auto values = values_.first(size_t{1} << (2 * block.size));
    std::ranges::fill(values, 0);
    side_.Block(place, block, values);
  }
  // If there is none, the first, of which Coefficients() then says that it is
  // too large.
  H265Spot Last(const H265Block &block, H265Spot) {
    return LastOfH265Block(block, values_);
  }
  bool HasSquare(const H265Block &block, const H265SquarePlace &at, bool) {
    H265Square square;
    Coefficients(block, at, square);
    return square.count > 0;
  }
  void Coefficients(const H265Block &block, const H265SquarePlace &at,
                    H265Square &square) {
    const H265Scan &spots = kH265Scans[block.scan][2];
    for (uint32_t spot = at.first + 1; spot-- > 0;) {
      int32_t value = values_[((at.row * 4 + spots.rows[spot]) << block.size) +
                              at.column * 4 + spots.columns[spot]];
      bool must = at.has_first && spot == at.first;
      if (value == 0 && !must) continue;
      if (value < 0) square.signs |= 1U << (15 - square.count);
      uint32_t size = value < 0 ? 0U - static_cast<uint32_t>(value)
                                : static_cast<uint32_t>(value);
      square.Add(
          spot, value == 0 ? UINT16_MAX : std::min(size, uint32_t{UINT16_MAX}));
    }
  }
  void EndBlock(const H265Block &) {}

 private:
  Side &side_;
  std::span<int32_t, 1024> values_;
};

template <class Side>
class H265BlockTaker {
 public:
  H265BlockTaker(Side &side, const H265Place &place,
                 std::span<int32_t, 1024> values)
      : side_(side), place_(place), values_(values) {}

  void BeginBlock(const H265Place &, H265Block &block) {
    std::ranges::fill(values_.first(size_t{1} << (2 * block.size)), 0);
  }
  H265Spot Last(const H265Block &, H265Spot value) { return value; }
  bool HasSquare(const H265Block &, const H265SquarePlace &, bool value) {
    return value;
  }
  void Coefficients(const H265Block &block, const H265SquarePlace &at,
                    H265Square &square) {
    const H265Scan &spots = kH265Scans[block.scan][2];
    for (uint32_t i = 0; i < square.count; ++i) {
      uint32_t spot = square.spots[i];
      int32_t size = square.sizes[i];
      values_[((at.row * 4 + spots.rows[spot]) << block.size) + at.column * 4 +
              spots.columns[spot]] = square.IsNegative(i) ? -size : size;
    }
  }
  void EndBlock(H265Block &block) {
    side_.Block(place_, block, values_.first(size_t{1} << (2 * block.size)));
  }

 private:
  Side &side_;
  const H265Place &place_;
  std::span<int32_t, 1024> values_;
};

// Whether a side has the coefficients of a block all at once.
template <class Side>
concept HasH265Blocks =
    requires(Side &side, const H265Place &place, H265Block &block,
             std::span<int32_t> values) { side.Block(place, block, values); };

// A side has the methods of H265Syntax. Those for coefficients are BeginBlock()
// to EndBlock(); instead of them it may have Block().
template <class In, class Out>
class H265Walk {
 public:
  // All must outlive this. `slice` must be the one that `picture` began with,
  // or go on with it, and if it depends on another the next one.
  H265Walk(const H265ParameterSets::Slice &slice, H265Picture &picture, In &in,
           Out &out)
      : slice_(slice),
        sequence_(slice.sequence),
        parameters_(slice.parameters),
        header_(slice.header),
        picture_(picture),
        in_(in),
        out_(out),
        chroma_(slice.sequence.planes_chroma()) {
    place_.picture = &picture;
  }

  // False if the elements that `in` gives are none that a stream may have, or
  // if it has no more. It may give any: `out` gets none that a stream may not
  // have.
  bool Run();

 private:
  // Which chroma blocks have coefficients: for both planes, a bit for each
  // half.
  using Halves = std::array<uint32_t, 2>;

  template <class Value, class Element>
  Value Pass(Element element) {
    Value value = element(in_, Value{});
    // A writer that has no way to say it writes another.
    if (element(out_, value) != value) is_valid_ = false;
    return value;
  }
  // One that is from `least` to `most`. Another makes the walk stop soon.
  template <class Value, class Element>
  Value Pass(Value least, Value most, Element element) {
    Value value = element(in_, Value{});
    if (value < least || value > most) {
      is_valid_ = false;
      value = least;
    }
    if (element(out_, value) != value) is_valid_ = false;
    return value;
  }

  // Whether the tree of this sample is of the same slice and tile
  // (6.4.1). Trees that come later are of none.
  bool IsAvailable(uint32_t x, uint32_t y) const {
    uint32_t tree = picture_.TreeOf(x, y);
    return picture_.SliceOf(tree) == header_.slice_address &&
           picture_.TileOf(tree) == picture_.TileOf(place_.tree);
  }
  // The one to the left of a sample, or nullptr.
  const H265Cell *Left(uint32_t x, uint32_t y) const {
    return x > 0 && IsAvailable(x - 1, y) ? &picture_.At(x - 1, y) : nullptr;
  }
  const H265Cell *Above(uint32_t x, uint32_t y) const {
    return y > 0 && IsAvailable(x, y - 1) ? &picture_.At(x, y - 1) : nullptr;
  }
  template <class Test>
  uint32_t CountNear(uint32_t x, uint32_t y, Test test) const {
    const H265Cell *left = Left(x, y);
    const H265Cell *above = Above(x, y);
    return (left != nullptr && test(*left) ? 1U : 0U) +
           (above != nullptr && test(*above) ? 1U : 0U);
  }

  void Padding() {
    uint8_t value = in_.Padding(0);
    if (out_.Padding(value) != value) is_valid_ = false;
  }
  bool BeginsTile(uint32_t place) const;
  // Whether `tree` is the first one of a row in its tile.
  bool BeginsRow(uint32_t tree) const;
  // Chooses the contexts of the tree at `place`.
  void Start(uint32_t place, bool is_first);
  void Offsets();
  void OffsetsOf(uint32_t plane, H265Picture::Offsets &offsets);
  void Tree(uint32_t x, uint32_t y, uint32_t size, uint32_t depth);
  void BeginQuantizer(uint32_t x, uint32_t y);
  void Coding();
  // Fills the coding block.
  template <class Change>
  void FillCoding(Change change) {
    uint32_t side = 1U << place_.size;
    picture_.Fill(place_.x, place_.y, side, side, change);
  }
  void Samples();
  void Modes();
  uint32_t LumaMode(uint32_t number, uint32_t x, uint32_t y, bool is_foreseen);
  uint32_t ChromaMode(uint32_t luma);
  // Whether all of the motion is that of a candidate, for a block with only one
  // part.
  bool Motion();
  bool Predict(H265Part part);
  uint32_t Candidate(const H265Part &part);
  void Vector(H265Part &part);
  // `first` is the block that this is a quarter of, which has its chroma if it
  // is too small to have its own.
  void Transform(const H265Transform &transform, const H265Transform &first,
                 uint32_t number, Halves before);
  uint32_t HasChroma(const H265Transform &transform, uint32_t plane,
                     uint32_t first, bool is_split, uint32_t before);
  void Quantizers(bool has_chroma);
  void Residuals(const H265Transform &transform, const H265Transform &first,
                 uint32_t number, bool has_luma, Halves chroma);
  void Residual(H265Block block);
  // Passes the coefficients of `block` on, square by square, and gives how many
  // are not 0.
  template <class Giver, class Taker>
  uint32_t Squares(Giver &giver, Taker &taker, H265Block &block);
  // That to `out`.
  template <class Giver>
  uint32_t SquaresTo(Giver &giver, H265Block &block);

  const H265ParameterSets::Slice &slice_;
  const H265Sequence &sequence_;
  const H265Parameters &parameters_;
  const H265SliceHeader &header_;
  H265Picture &picture_;
  In &in_;
  Out &out_;
  uint32_t chroma_;
  H265Place place_;
  bool is_lossless_ = false;
  // How often the coding block may be split for its transforms.
  uint32_t most_depth_ = 0;
  // Whether this group of coding blocks has its quantizer.
  bool has_quantizer_ = false;
  bool has_chroma_quantizer_ = false;
  // Whether no group has begun since the contexts did.
  bool begins_quantizers_ = false;
  bool is_valid_ = true;
  // Of sides that have a block's coefficients all at once.
  std::array<int32_t, 1024> given_ = {};
  std::array<int32_t, 1024> taken_ = {};
};

template <class In, class Out>
H265Walk(const H265ParameterSets::Slice &, H265Picture &, In &,
         Out &) -> H265Walk<In, Out>;

template <class In, class Out>
bool H265Walk<In, Out>::BeginsTile(uint32_t place) const {
  return place == 0 || picture_.TileOf(picture_.TreeAt(place - 1)) !=
                           picture_.TileOf(picture_.TreeAt(place));
}

template <class In, class Out>
bool H265Walk<In, Out>::BeginsRow(uint32_t tree) const {
  return tree % picture_.columns() == 0 ||
         picture_.TileOf(tree - 1) != picture_.TileOf(tree);
}

template <class In, class Out>
void H265Walk<In, Out>::Start(uint32_t place, bool is_first) {
  uint32_t tree = picture_.TreeAt(place);
  H265Start start = H265Start::kAnew;
  if (BeginsTile(place)) {
    start = H265Start::kAnew;
  } else if (parameters_.has_wavefronts && BeginsRow(tree)) {
    uint32_t columns = picture_.columns();
    // The second tree of the row above must be there.
    bool has_above = false;
    if (tree >= columns && (tree + 1) % columns != 0) {
      uint32_t above = tree - columns + 1;
      has_above = picture_.SliceOf(above) == header_.slice_address &&
                  picture_.TileOf(above) == picture_.TileOf(tree);
    }
    if (has_above) start = H265Start::kAbove;
  } else if (!is_first) {
    return;
  } else if (header_.is_dependent) {
    start = H265Start::kBefore;
  }
  in_.Start(start);
  out_.Start(start);
  if (start != H265Start::kBefore) {
    picture_.last_quantizer = header_.quantizer;
  }
}

template <class In, class Out>
bool H265Walk<In, Out>::Run() {
  uint32_t first = picture_.PlaceOf(header_.address);
  for (uint32_t place = first;; ++place) {
    uint32_t tree = picture_.TreeAt(place);
    place_.tree = tree;
    picture_.Enter(tree, header_.slice_address);
    Start(place, place == first);
    if (header_.has_luma_offsets || header_.has_chroma_offsets) Offsets();
    uint32_t size = sequence_.tree;
    Tree(tree % picture_.columns() << size, tree / picture_.columns() << size,
         size, 0);
    if (!is_valid_ || !in_.ok() || !out_.ok()) return false;
    if (parameters_.has_wavefronts && !BeginsRow(tree) && BeginsRow(tree - 1)) {
      in_.KeepForBelow();
      out_.KeepForBelow();
    }
    picture_.set_next(place + 1);
    if (Pass<bool>([&](auto &side, bool value) {
          return side.EndOfSlice(place_, value);
        })) {
      in_.KeepForNext();
      out_.KeepForNext();
      Padding();
      return is_valid_ && in_.ok() && out_.ok();
    }
    if (place + 1 == picture_.trees()) return false;
    uint32_t next = picture_.TreeAt(place + 1);
    if (BeginsTile(place + 1) ||
        (parameters_.has_wavefronts && BeginsRow(next))) {
      in_.EndOfPart();
      out_.EndOfPart();
      Padding();
      in_.Restart();
      out_.Restart();
    }
  }
}

template <class In, class Out>
void H265Walk<In, Out>::Offsets() {
  uint32_t tree = place_.tree;
  uint32_t columns = picture_.columns();
  uint32_t x = tree % columns << sequence_.tree;
  uint32_t y = tree / columns << sequence_.tree;
  H265Picture::Offsets &offsets = picture_.OffsetsOf(tree);
  auto merges = [&](bool is_above) {
    return Pass<bool>([&](auto &side, bool value) {
      return side.MergesOffsets(place_, is_above, value);
    });
  };
  if (Left(x, y) != nullptr && merges(false)) {
    offsets = picture_.OffsetsOf(tree - 1);
    return;
  }
  if (Above(x, y) != nullptr && merges(true)) {
    offsets = picture_.OffsetsOf(tree - columns);
    return;
  }
  if (header_.has_luma_offsets) OffsetsOf(0, offsets);
  if (!header_.has_chroma_offsets) return;
  OffsetsOf(1, offsets);
  OffsetsOf(2, offsets);
}

template <class In, class Out>
void H265Walk<In, Out>::OffsetsOf(uint32_t plane,
                                  H265Picture::Offsets &offsets) {
  // The second chroma plane has the type and the class of the first.
  uint32_t type = offsets[1];
  if (plane < 2) {
    type = Pass<uint32_t>(0, 2, [&](auto &side, uint32_t value) {
      return side.OffsetType(place_, plane, value);
    });
  }
  offsets[plane] = static_cast<uint8_t>(type);
  if (type == 0) return;
  uint32_t bits = plane == 0 ? sequence_.luma_bits : sequence_.chroma_bits;
  uint32_t most = (1U << (std::min(bits, 10U) - 5)) - 1;
  std::array<uint32_t, 4> sizes = {};
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t before = i > 0 ? sizes[i - 1] : 0;
    sizes[i] = Pass<uint32_t>(0, most, [&](auto &side, uint32_t value) {
      return side.Offset(place_, plane, type, i, before, most, value);
    });
  }
  if (type == 1) {
    for (uint32_t size : sizes) {
      if (size == 0) continue;
      Pass<bool>([&](auto &side, bool value) {
        return side.OffsetSign(place_, value);
      });
    }
    Pass<uint32_t>(0, 31, [&](auto &side, uint32_t value) {
      return side.OffsetBand(place_, plane, value);
    });
  } else if (plane < 2) {
    offsets[3] = static_cast<uint8_t>(
        Pass<uint32_t>(0, 3, [&](auto &side, uint32_t value) {
          return side.OffsetEdge(place_, plane, value);
        }));
  }
}

template <class In, class Out>
void H265Walk<In, Out>::Tree(uint32_t x, uint32_t y, uint32_t size,
                             uint32_t depth) {
  uint32_t side = 1U << size;
  place_.x = x;
  place_.y = y;
  place_.size = size;
  place_.depth = depth;
  bool is_split = size > sequence_.smallest_coding;
  if (is_split && x + side <= sequence_.width && y + side <= sequence_.height) {
    uint32_t near = CountNear(
        x, y, [&](const H265Cell &cell) { return cell.depth > depth; });
    is_split = Pass<bool>(
        [&](auto &out, bool value) { return out.Split(place_, near, value); });
  }
  auto is_group = [&](uint32_t most_depth) {
    return depth <= std::min(most_depth, sequence_.tree);
  };
  if (is_group(parameters_.has_quantizer_changes ? parameters_.quantizer_depth
                                                 : 0)) {
    has_quantizer_ = false;
    BeginQuantizer(x, y);
  }
  if (header_.has_chroma_quantizers &&
      is_group(parameters_.chroma_quantizer_depth)) {
    has_chroma_quantizer_ = false;
  }
  if (!is_split) {
    Coding();
    return;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t left = x + (i % 2) * (side / 2);
    uint32_t top = y + (i / 2) * (side / 2);
    if (left >= sequence_.width || top >= sequence_.height) continue;
    Tree(left, top, size - 1, depth + 1);
    if (!is_valid_ || !in_.ok()) return;
  }
}

// qPY_PRED (8.6.1)
template <class In, class Out>
void H265Walk<In, Out>::BeginQuantizer(uint32_t x, uint32_t y) {
  int32_t last = picture_.last_quantizer;
  uint32_t inside = (1U << sequence_.tree) - 1;
  int32_t left = (x & inside) != 0 ? picture_.At(x - 1, y).quantizer : last;
  int32_t above = (y & inside) != 0 ? picture_.At(x, y - 1).quantizer : last;
  place_.foreseen_quantizer = (left + above + 1) >> 1;
  place_.quantizer = place_.foreseen_quantizer;
}

template <class In, class Out>
void H265Walk<In, Out>::Coding() {
  uint32_t x = place_.x;
  uint32_t y = place_.y;
  bool is_i = header_.type == H265SliceType::kI;
  if (!has_quantizer_) place_.quantizer = place_.foreseen_quantizer;
  place_.is_intra = is_i;
  place_.shape = H265Shape::kWhole;
  is_lossless_ =
      parameters_.may_be_lossless && Pass<bool>([&](auto &side, bool value) {
        return side.Lossless(place_, value);
      });
  bool is_skipped = false;
  if (!is_i) {
    uint32_t near = CountNear(x, y, [](const H265Cell &cell) {
      return cell.kind == H265Kind::kSkipped;
    });
    is_skipped = Pass<bool>([&](auto &side, bool value) {
      return side.Skipped(place_, near, value);
    });
  }
  if (!is_i && !is_skipped) {
    place_.is_intra = Pass<bool>(
        [&](auto &side, bool value) { return side.Intra(place_, value); });
  }
  H265Cell cell;
  cell.kind = is_skipped        ? H265Kind::kSkipped
              : place_.is_intra ? H265Kind::kIntra
                                : H265Kind::kMotion;
  cell.depth = static_cast<uint8_t>(place_.depth);
  cell.coding = static_cast<uint8_t>(place_.size);
  cell.transform = cell.coding;
  cell.is_lossless = is_lossless_;
  cell.quantizer = static_cast<int8_t>(place_.quantizer);
  FillCoding([&](H265Cell &other) { other = cell; });
  picture_.last_quantizer = place_.quantizer;
  uint32_t side = 1U << place_.size;
  if (is_skipped) {
    auto candidate = static_cast<uint8_t>(
        Candidate({.x = x, .y = y, .width = side, .height = side}));
    FillCoding([&](H265Cell &other) { other.candidate = candidate; });
    return;
  }
  bool is_smallest = place_.size == sequence_.smallest_coding;
  if (!place_.is_intra || is_smallest) {
    bool may_be_unequal = sequence_.has_unequal_halves && !is_smallest;
    place_.shape = Pass<H265Shape>([&](auto &out, H265Shape value) {
      return out.Shape(place_, is_smallest, may_be_unequal, value);
    });
    uint8_t shape = static_cast<uint8_t>(place_.shape);
    FillCoding([&](H265Cell &other) { other.shape = shape; });
  }
  bool has_residual = true;
  if (place_.is_intra) {
    if (place_.shape == H265Shape::kWhole && sequence_.has_samples &&
        place_.size >= sequence_.smallest_samples &&
        place_.size <= sequence_.largest_samples &&
        Pass<bool>([&](auto &out, bool value) {
          return out.HasSamples(place_, value);
        })) {
      Samples();
      return;
    }
    Modes();
  } else if (!Motion()) {
    has_residual = Pass<bool>(
        [&](auto &out, bool value) { return out.HasResidual(place_, value); });
  }
  if (!is_valid_ || !has_residual) return;
  most_depth_ = place_.is_intra
                    ? sequence_.intra_depth +
                          (place_.shape == H265Shape::kQuarters ? 1 : 0)
                    : sequence_.motion_depth;
  H265Transform transform = {.x = x, .y = y, .size = place_.size, .depth = 0};
  Transform(transform, transform, 0, {3, 3});
  picture_.last_quantizer = place_.quantizer;
}

template <class In, class Out>
void H265Walk<In, Out>::Samples() {
  Padding();
  uint32_t count = 1U << (2 * place_.size);
  // Of both chroma planes together.
  uint32_t chroma = chroma_ == 0 ? 0
                                 : count * 2 >> (chroma_ == 1   ? 2
                                                 : chroma_ == 2 ? 1
                                                                : 0);
  uint32_t bits = count * sequence_.luma_sample_bits +
                  chroma * sequence_.chroma_sample_bits;
  absl::FixedArray<uint8_t> samples(bits / 8);
  in_.Samples(absl::MakeSpan(samples));
  out_.Samples(absl::MakeSpan(samples));
}

template <class In, class Out>
void H265Walk<In, Out>::Modes() {
  uint32_t count = place_.shape == H265Shape::kQuarters ? 4 : 1;
  uint32_t side = (1U << place_.size) / (count == 4 ? 2 : 1);
  std::array<bool, 4> are_foreseen = {};
  for (uint32_t i = 0; i < count; ++i) {
    are_foreseen[i] = Pass<bool>([&](auto &out, bool value) {
      return out.IsForeseen(place_, i, value);
    });
  }
  std::array<uint32_t, 4> modes = {};
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t x = place_.x + i % 2 * side;
    uint32_t y = place_.y + i / 2 * side;
    modes[i] = LumaMode(i, x, y, are_foreseen[i]);
    auto mode = static_cast<uint8_t>(modes[i]);
    picture_.Fill(x, y, side, side, [&](H265Cell &cell) { cell.mode = mode; });
  }
  if (chroma_ == 0) return;
  place_.chroma_modes.fill(ChromaMode(modes[0]));
  if (chroma_ != 3) return;
  for (uint32_t i = 1; i < count; ++i) {
    place_.chroma_modes[i] = ChromaMode(modes[i]);
  }
}

// 8.4.2
template <class In, class Out>
uint32_t H265Walk<In, Out>::LumaMode(uint32_t number, uint32_t x, uint32_t y,
                                     bool is_foreseen) {
  constexpr uint32_t kPlanar = 0;
  constexpr uint32_t kDc = H265Cell::kDc;
  constexpr uint32_t kVertical = 26;
  auto mode_of = [](const H265Cell *cell) {
    return cell != nullptr && cell->is_intra() ? uint32_t{cell->mode} : kDc;
  };
  uint32_t left = mode_of(Left(x, y));
  // Not from the row of trees above.
  bool is_inside = (y & ((1U << sequence_.tree) - 1)) != 0;
  uint32_t above = is_inside ? mode_of(Above(x, y)) : kDc;
  std::array<uint32_t, 3> modes = {left, above, kVertical};
  if (left != above) {
    if (left != kPlanar && above != kPlanar) {
      modes[2] = kPlanar;
    } else if (left != kDc && above != kDc) {
      modes[2] = kDc;
    }
  } else if (left < 2) {
    modes = {kPlanar, kDc, kVertical};
  } else {
    // And the angles beside it.
    modes = {left, 2 + (left + 29) % 32, 2 + (left - 2 + 1) % 32};
  }
  if (is_foreseen) {
    return modes[Pass<uint32_t>(0, 2, [&](auto &side, uint32_t value) {
      return side.ForeseenMode(place_, modes, value);
    })];
  }
  auto mode = Pass<uint32_t>(0, 31, [&](auto &side, uint32_t value) {
    return side.OtherMode(place_, number, modes, value);
  });
  std::ranges::sort(modes);
  for (uint32_t other : modes) mode += mode >= other ? 1 : 0;
  return mode;
}

// 8.4.3
template <class In, class Out>
uint32_t H265Walk<In, Out>::ChromaMode(uint32_t luma) {
  static constexpr std::array<uint8_t, 4> kModes = {0, 26, 10, 1};
  // What stands for one that is that of luma already.
  constexpr uint32_t kOther = 34;
  // Those for 4:2:2, where a sample is twice as wide as high (table 8-3).
  static constexpr std::array<uint8_t, 35> kWide = {
      0,  1,  2,  2,  2,  2,  3,  5,  7,  8,  10, 11, 13, 15, 16, 18, 19, 20,
      21, 22, 23, 23, 24, 24, 25, 25, 26, 27, 27, 28, 28, 29, 29, 30, 31};
  auto number = Pass<uint32_t>(0, 4, [&](auto &side, uint32_t value) {
    return side.ChromaMode(place_, luma, value);
  });
  uint32_t mode = luma;
  if (number < 4) mode = kModes[number] == luma ? kOther : kModes[number];
  return chroma_ == 2 ? kWide[mode] : mode;
}

template <class In, class Out>
bool H265Walk<In, Out>::Motion() {
  uint32_t side = 1U << place_.size;
  // Where the second part begins, in quarters of the block.
  uint32_t first = 4;
  bool are_rows = false;
  switch (place_.shape) {
    case H265Shape::kWhole:
      return Predict(
          {.x = place_.x, .y = place_.y, .width = side, .height = side});
    case H265Shape::kQuarters:
      for (uint32_t i = 0; i < 4; ++i) {
        Predict({.x = place_.x + i % 2 * (side / 2),
                 .y = place_.y + i / 2 * (side / 2),
                 .width = side / 2,
                 .height = side / 2,
                 .number = i});
      }
      return false;
    case H265Shape::kRows:
    case H265Shape::kTop:
    case H265Shape::kBottom:
      are_rows = true;
      first = place_.shape == H265Shape::kRows  ? 2
              : place_.shape == H265Shape::kTop ? 1
                                                : 3;
      break;
    case H265Shape::kColumns:
    case H265Shape::kLeft:
    case H265Shape::kRight:
      first = place_.shape == H265Shape::kColumns ? 2
              : place_.shape == H265Shape::kLeft  ? 1
                                                  : 3;
      break;
  }
  uint32_t border = side / 4 * first;
  if (are_rows) {
    Predict({.x = place_.x, .y = place_.y, .width = side, .height = border});
    Predict({.x = place_.x,
             .y = place_.y + border,
             .width = side,
             .height = side - border,
             .number = 1});
  } else {
    Predict({.x = place_.x, .y = place_.y, .width = border, .height = side});
    Predict({.x = place_.x + border,
             .y = place_.y,
             .width = side - border,
             .height = side,
             .number = 1});
  }
  return false;
}

template <class In, class Out>
uint32_t H265Walk<In, Out>::Candidate(const H265Part &part) {
  uint32_t most = header_.merge_candidates - 1;
  if (most == 0) return 0;
  return Pass<uint32_t>(0, most, [&](auto &side, uint32_t value) {
    return side.Candidate(place_, part, most, value);
  });
}

template <class In, class Out>
bool H265Walk<In, Out>::Predict(H265Part part) {
  if (Pass<bool>([&](auto &side, bool value) {
        return side.Merges(place_, part, value);
      })) {
    auto candidate = static_cast<uint8_t>(Candidate(part));
    picture_.Fill(part.x, part.y, part.width, part.height,
                  [&](H265Cell &cell) { cell.candidate = candidate; });
    return true;
  }
  constexpr uint32_t kBoth = 2;
  uint32_t lists = 0;
  if (header_.type == H265SliceType::kB) {
    // The smallest parts have only one.
    bool may_be_both = part.width + part.height != 12;
    lists = Pass<uint32_t>(
        0, may_be_both ? kBoth : 1, [&](auto &side, uint32_t value) {
          return side.Lists(place_, part, may_be_both, value);
        });
  }
  for (uint32_t list = 0; list < 2; ++list) {
    if (lists != kBoth && lists != list) continue;
    part.list = list;
    uint32_t most = header_.references[list] - 1;
    uint32_t reference = 0;
    if (most > 0) {
      reference = Pass<uint32_t>(0, most, [&](auto &side, uint32_t value) {
        return side.Reference(place_, part, most, value);
      });
    }
    part.references[list] = static_cast<int32_t>(reference);
    // The motion of the second list may be none, if there is that of the first.
    if (list == 0 || lists != kBoth || !header_.has_no_second_motion) {
      Vector(part);
    }
    picture_.Fill(part.x, part.y, part.width, part.height, [&](H265Cell &cell) {
      cell.references[list] = static_cast<int8_t>(reference);
      for (size_t i = 0; i < 2; ++i) {
        cell.motion[list][i] = static_cast<int16_t>(part.motion[list][i]);
      }
    });
    Pass<bool>([&](auto &side, bool value) {
      return side.Predictor(place_, part, value);
    });
  }
  return false;
}

template <class In, class Out>
void H265Walk<In, Out>::Vector(H265Part &part) {
  std::array<int32_t, 2> motion = in_.Motion(place_, part, {});
  for (int32_t &value : motion) {
    if (value >= INT16_MIN && value <= INT16_MAX) continue;
    is_valid_ = false;
    value = 0;
  }
  out_.Motion(place_, part, motion);
  part.motion[part.list] = motion;
}

template <class In, class Out>
uint32_t H265Walk<In, Out>::HasChroma(const H265Transform &transform,
                                      uint32_t plane, uint32_t first,
                                      bool is_split, uint32_t before) {
  if (before == 0) return 0;
  uint32_t has = 0;
  // Each half is a block of its own, unless both are split.
  uint32_t count = chroma_ == 2 && (!is_split || transform.size == 3) ? 2 : 1;
  for (uint32_t half = 0; half < count; ++half) {
    if (Pass<bool>([&](auto &side, bool value) {
          return side.HasChroma(place_, transform, plane, half, {first, has},
                                value);
        })) {
      has |= 1U << half;
    }
  }
  return has;
}

template <class In, class Out>
void H265Walk<In, Out>::Transform(const H265Transform &transform,
                                  const H265Transform &first, uint32_t number,
                                  Halves before) {
  uint32_t size = transform.size;
  bool is_quartered = place_.is_intra && place_.shape == H265Shape::kQuarters &&
                      transform.depth == 0;
  // interSplitFlag
  bool must_split = !place_.is_intra && sequence_.motion_depth == 0 &&
                    place_.shape != H265Shape::kWhole && transform.depth == 0;
  bool is_split =
      size > sequence_.largest_transform || is_quartered || must_split;
  if (size <= sequence_.largest_transform &&
      size > sequence_.smallest_transform && transform.depth < most_depth_ &&
      !is_quartered) {
    is_split = Pass<bool>([&](auto &side, bool value) {
      return side.SplitTransform(place_, transform, value);
    });
  }
  Halves chroma = {};
  if (chroma_ == 3 || (chroma_ != 0 && size > 2)) {
    chroma[0] = HasChroma(transform, 1, 0, is_split, before[0]);
    chroma[1] = HasChroma(transform, 2, chroma[0], is_split, before[1]);
  } else if (chroma_ != 0) {
    chroma = before;
  }
  if (is_split) {
    uint32_t side = (1U << size) / 2;
    for (uint32_t i = 0; i < 4 && is_valid_ && in_.ok(); ++i) {
      Transform({.x = transform.x + i % 2 * side,
                 .y = transform.y + i / 2 * side,
                 .size = size - 1,
                 .depth = transform.depth + 1},
                transform, i, chroma);
    }
    return;
  }
  bool has_chroma = chroma[0] != 0 || chroma[1] != 0;
  bool has_luma = true;
  if (place_.is_intra || transform.depth > 0 || has_chroma) {
    uint32_t planes = (chroma[0] != 0 ? 1U : 0U) + (chroma[1] != 0 ? 2U : 0U);
    has_luma = Pass<bool>([&](auto &side, bool value) {
      return side.HasLuma(place_, transform, planes, value);
    });
  }
  auto log = static_cast<uint8_t>(size);
  picture_.Fill(transform.x, transform.y, 1U << size, 1U << size,
                [&](H265Cell &cell) { cell.transform = log; });
  if (!has_luma && !has_chroma) return;
  Quantizers(has_chroma);
  Residuals(transform, first, number, has_luma, chroma);
}

template <class In, class Out>
void H265Walk<In, Out>::Quantizers(bool has_chroma) {
  if (parameters_.has_quantizer_changes && !has_quantizer_) {
    auto change = Pass<int32_t>(-64, 64, [&](auto &side, int32_t value) {
      return side.QuantizerChange(place_, value);
    });
    has_quantizer_ = true;
    // 8.6.1
    int32_t below = 6 * (static_cast<int32_t>(sequence_.luma_bits) - 8);
    int32_t range = 52 + below;
    int32_t sum = place_.foreseen_quantizer + change + below;
    place_.quantizer = (sum % range + range) % range - below;
    auto quantizer = static_cast<int8_t>(place_.quantizer);
    FillCoding([&](H265Cell &cell) { cell.quantizer = quantizer; });
  }
  if (header_.has_chroma_quantizers && has_chroma && !is_lossless_ &&
      !has_chroma_quantizer_) {
    has_chroma_quantizer_ = true;
    bool changes = Pass<bool>([&](auto &side, bool value) {
      return side.ChangesChromaQuantizer(place_, value);
    });
    uint32_t most = parameters_.chroma_quantizers - 1;
    if (changes && most > 0) {
      Pass<uint32_t>(0, most, [&](auto &side, uint32_t value) {
        return side.ChromaQuantizer(place_, most, value);
      });
    }
  }
}

template <class In, class Out>
void H265Walk<In, Out>::Residuals(const H265Transform &transform,
                                  const H265Transform &first, uint32_t number,
                                  bool has_luma, Halves chroma) {
  if (has_luma) {
    Residual({.x = transform.x,
              .y = transform.y,
              .size = transform.size,
              .number = number,
              .mode = picture_.At(transform.x, transform.y).mode});
  }
  // Four blocks of 4x4 of luma have one of chroma together, after the last.
  bool is_small = chroma_ != 3 && transform.size == 2;
  if (is_small && number != 3) return;
  const H265Transform &place = is_small ? first : transform;
  uint32_t size = place.size - (chroma_ == 3 ? 0 : 1);
  // Which quarter of the coding block, if they have modes of their own.
  uint32_t quarter = 0;
  if (chroma_ == 3 && place_.shape == H265Shape::kQuarters) {
    uint32_t half = place_.size - 1;
    quarter = ((transform.y - place_.y) >> half) * 2 +
              ((transform.x - place_.x) >> half);
  }
  for (uint32_t plane = 1; plane < 3; ++plane) {
    for (uint32_t half = 0; half < 2; ++half) {
      if ((chroma[plane - 1] >> half & 1) == 0) continue;
      Residual({.x = place.x,
                .y = place.y + (half << size),
                .size = size,
                .plane = plane,
                .number = half,
                .mode = place_.chroma_modes[quarter]});
    }
  }
}

template <class In, class Out>
template <class Giver>
uint32_t H265Walk<In, Out>::SquaresTo(Giver &giver, H265Block &block) {
  if constexpr (HasH265Blocks<Out>) {
    H265BlockTaker<Out> taker(out_, place_, std::span(taken_));
    return Squares(giver, taker, block);
  } else {
    return Squares(giver, out_, block);
  }
}

template <class In, class Out>
template <class Giver, class Taker>
uint32_t H265Walk<In, Out>::Squares(Giver &giver, Taker &taker,
                                    H265Block &block) {
  giver.BeginBlock(place_, block);
  if (block.skips_transform && !block.may_skip_transform) {
    is_valid_ = false;
    return 0;
  }
  taker.BeginBlock(place_, block);
  H265Spot last = giver.Last(block, {});
  taker.Last(block, last);
  const H265Scan &squares = kH265Scans[block.scan][block.size - 2];
  // By row a bit for each square that has any, with one more row below.
  std::array<uint32_t, 9> has = {};
  uint32_t top = last.number / 16;
  uint32_t total = 0;
  for (uint32_t i = top + 1; i-- > 0;) {
    uint32_t column = squares.columns[i];
    uint32_t row = squares.rows[i];
    H265SquarePlace at = {.number = i,
                          .column = column,
                          .row = row,
                          .near = (has[row] >> (column + 1) & 1) |
                                  (has[row + 1] >> column & 1) << 1,
                          .first = i == top ? last.number % 16 : 15,
                          .has_first = i == top,
                          .has_any = i < top && i > 0};
    if (at.has_any) {
      bool is_coded = giver.HasSquare(block, at, false);
      taker.HasSquare(block, at, is_coded);
      if (!is_coded) continue;
    }
    has[row] |= 1U << column;
    H265Square square;
    giver.Coefficients(block, at, square);
    for (uint32_t j = 0; j < square.count; ++j) {
      // Of the largest only the negative one is a coefficient.
      if (square.sizes[j] >
          kH265MostCoefficient + (square.IsNegative(j) ? 1 : 0)) {
        is_valid_ = false;
        return 0;
      }
    }
    total += square.count;
    taker.Coefficients(block, at, square);
  }
  giver.EndBlock(block);
  taker.EndBlock(block);
  return total;
}

template <class In, class Out>
void H265Walk<In, Out>::Residual(H265Block block) {
  if (!is_valid_ || !in_.ok()) return;
  block.is_intra = place_.is_intra;
  bool is_like_luma = block.plane == 0 || chroma_ == 3;
  if (block.is_intra &&
      (block.size == 2 || (block.size == 3 && is_like_luma))) {
    // 7.4.9.11
    bool is_level = block.mode >= 6 && block.mode <= 14;
    bool is_upright = block.mode >= 22 && block.mode <= 30;
    block.scan = is_level ? 2 : is_upright ? 1 : 0;
  }
  block.hides_signs = parameters_.hides_signs && !is_lossless_;
  block.may_skip_transform =
      parameters_.may_skip_transform && !is_lossless_ &&
      block.size <= parameters_.largest_skipped_transform;
  uint32_t count = 0;
  if constexpr (HasH265Blocks<In>) {
    H265BlockGiver<In> giver(in_, std::span(given_));
    count = SquaresTo(giver, block);
  } else {
    count = SquaresTo(in_, block);
  }
  if (!is_valid_) return;
  // In samples of luma.
  bool is_narrow = block.plane != 0 && chroma_ != 3;
  bool is_low = block.plane != 0 && chroma_ == 1;
  auto bit = static_cast<uint8_t>(1U << block.plane);
  picture_.Fill(block.x, block.y, 1U << (block.size + (is_narrow ? 1 : 0)),
                1U << (block.size + (is_low ? 1 : 0)), [&](H265Cell &cell) {
                  cell.has |= bit;
                  if (block.plane == 0) {
                    cell.count = static_cast<uint8_t>(std::min(count, 255U));
                  }
                });
}

// Writes the sizes of the parts of a slice's data (7.4.7.1) into its header.
// `parts` is where each but the first begins in `payload`. Nothing is written
// if they are not as many as the header has, or if one does not fit.
void FillPartSizes(const H265SliceHeader &header, std::span<const size_t> parts,
                   std::span<uint8_t> payload);
// Writes zeros in their place.
void ClearPartSizes(const H265SliceHeader &header, std::span<uint8_t> payload);
// Whether the payload of a slice has the sizes that FillPartSizes() gives.
// `parts` are where the parts begin in its data (H265Syntax::parts()).
bool HasRightPartSizes(const H265SliceHeader &header,
                       std::span<const uint8_t> payload,
                       std::vector<size_t> parts);

// Tries slices one after the other, as their stream has them.
class H265SliceChecker {
 public:
  struct Found {
    // Where in the payload the slice ends.
    size_t end = 0;
    // HasRightPartSizes()
    bool has_right_sizes = false;
    // H265Picture::TakeWork() of the walk.
    uint64_t work = 0;
  };
  // Nothing if the walk over `slice`, whose payload is given, would not lead
  // back to the same bytes. A slice that depends on another needs that to be
  // the last one that was found right.
  std::optional<Found> Check(const H265ParameterSets::Slice &slice,
                             std::span<const uint8_t> payload);
  // What was tried so far is of another stream.
  void Forget() { picture_.Break(); }
  // Slices were found right elsewhere, and left this.
  void GoOnFrom(const H265Picture &picture, const H265KeptContexts &kept) {
    picture_ = picture;
    kept_in_ = kept;
    kept_out_ = kept;
  }

 private:
  H265Picture picture_;
  H265KeptContexts kept_in_;
  H265KeptContexts kept_out_;
};

// What the beginning of a slice shows.
struct H265SliceBeginning {
  // Whether a slice may go on like this.
  bool may_go_on = false;
  // How many bytes of the payload it took to know.
  size_t read = 0;
};
// `payload` are the first bytes of that of `slice`, which does not depend on
// another. `picture` is only used to work in.
H265SliceBeginning LookAtH265Slice(const H265ParameterSets::Slice &slice,
                                   std::span<const uint8_t> payload,
                                   H265Picture &picture);

}  // namespace refold

#endif  // REFOLD_H265_SLICE_H_
