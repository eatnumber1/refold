// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <utility>

#include "refold/h264_measures.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/mixing_coder.h"

namespace refold {
namespace {

using h264_measures::All;
using h264_measures::Rough;
using h264_measures::RoughWithSign;

// Kinds of bits.
enum Kind : uint32_t {
  kEnd,
  kPadding,
  kMergesOffsets,
  kOffsetType,
  kOffset,
  // Which offsets, and not how large.
  kOffsetPlace,
  kSplit,
  kLossless,
  kSkipped,
  kIntra,
  kShape,
  kIsForeseen,
  kForeseenMode,
  kOtherMode,
  kChromaMode,
  kMerges,
  kCandidate,
  kLists,
  kReference,
  // Each of these three is one for each coordinate.
  kMotionSize,
  kMotionBits = kMotionSize + 2,
  kMotionSign = kMotionBits + 2,
  kPredictor = kMotionSign + 2,
  kHasResidual,
  kSplitTransform,
  kHasLuma,
  kHasChroma,
  kQuantizerChange,
  kChromaQuantizer,
  kSkipsTransform,
  // The end of a large number.
  kRest,
  // Each of these is one for each size of block, of luma and of chroma.
  kLastColumn,
  kLastRow = kLastColumn + 8,
  kHasSquare = kLastRow + 8,
  kNotZero = kHasSquare + 8,
  kOverOne = kNotZero + 8,
  kOverTwo = kOverOne + 8,
  kLarger = kOverTwo + 8,
  kSign = kLarger + 8,
  kEndOfKinds = kSign + 8,
};
static_assert(kEndOfKinds <= H265Model::kKinds);

// How many pictures are remembered, and how many cells they have at most. The
// last picture is, if it is as large.
constexpr size_t kMostBefore = 6;
constexpr size_t kMostCells = 3'500'000;

// How many levels have decisions of their own.
constexpr uint32_t kMostUnary = 15;

// Residuals beyond this are taken for it: then no sum of them is too large.
constexpr int64_t kMostEdge = 1 << 18;

// Rough steps of the 32 columns or rows of a block.
constexpr uint32_t Step(uint32_t place) {
  if (place < 4) return place;
  if (place < 8) return place < 6 ? 4 : 5;
  return place < 12 ? 6 : place < 16 ? 7 : place < 24 ? 8 : 9;
}
constexpr uint32_t kNoStep = 11;

// What a coefficient of one row or column adds to each sample of it, times 256:
// by the logarithm of how many there are, by coefficient and by sample.
using Wave = std::array<std::array<int32_t, 32>, 32>;

// The cosine of `angle` times pi / 64, times 2^14.
constexpr int64_t Cosine(uint32_t angle) {
  constexpr std::array<int64_t, 33> kFirst = {
      16384, 16364, 16305, 16207, 16069, 15893, 15679, 15426, 15137,
      14811, 14449, 14053, 13623, 13160, 12665, 12140, 11585, 11003,
      10394, 9760,  9102,  8423,  7723,  7005,  6270,  5520,  4756,
      3981,  3196,  2404,  1606,  804,   0};
  angle %= 128;
  if (angle > 64) angle = 128 - angle;
  return angle > 32 ? -kFirst[64 - angle] : kFirst[angle];
}

constexpr Wave MakeWave(uint32_t size) {
  // The square root of 2 / 2^size, times 2^16.
  constexpr std::array<int64_t, 6> kScales = {0, 0, 46341, 32768, 23170, 16384};
  Wave wave = {};
  uint32_t side = 1U << size;
  for (uint32_t i = 0; i < side; ++i) {
    for (uint32_t j = 0; j < side; ++j) {
      // The first is even, and half as strong.
      uint32_t angle = i == 0 ? 16 : (2 * j + 1) * i * (32 >> size);
      int64_t value = Cosine(angle) * kScales[size];
      wave[i][j] = static_cast<int32_t>((value + (1 << 21)) >> 22);
    }
  }
  return wave;
}

constexpr std::array<Wave, 6> kWaves = {Wave{},      Wave{},      MakeWave(2),
                                        MakeWave(3), MakeWave(4), MakeWave(5)};
// That of luma blocks of 4x4 of intra (8.6.4.2).
constexpr Wave kSineWave = {{{58, 110, 148, 168},
                             {148, 148, 0, -148},
                             {168, -58, -148, 110},
                             {110, -168, 148, -58}}};

const Wave &WaveOf(const H265Block &block) {
  if (block.size == 2 && block.plane == 0 && block.is_intra) return kSineWave;
  return kWaves[block.size];
}

int32_t SignOf(int32_t value) { return value > 0 ? 1 : value < 0 ? -1 : 0; }

// What a cell says, or `none` if it is not there.
template <class Value>
int32_t Of(const H265Cell *cell, Value H265Cell::*member, int32_t none) {
  return cell == nullptr ? none : static_cast<int32_t>(cell->*member);
}
int32_t KindOf(const H265Cell *cell) { return Of(cell, &H265Cell::kind, 0); }
int32_t CountOf(const H265Cell *cell) {
  return Rough(Of(cell, &H265Cell::count, 0));
}
int32_t CandidateOf(const H265Cell *cell) {
  return Of(cell, &H265Cell::candidate, 12);
}
bool IsMerged(const H265Cell *cell) {
  return CandidateOf(cell) < H265Cell::kNoCandidate;
}
int32_t ModeOf(const H265Cell *cell) {
  return cell != nullptr && cell->is_intra() ? cell->mode : 40;
}
// Whether it has coefficients of a plane, or 2.
int32_t Has(const H265Cell *cell, uint32_t plane) {
  return cell == nullptr ? 2 : cell->has >> plane & 1;
}
// Which lists it uses.
int32_t ListsOf(const H265Cell *cell) {
  if (cell == nullptr) return 9;
  return (cell->references[0] >= 0 ? 1 : 0) +
         (cell->references[1] >= 0 ? 2 : 0) + (IsMerged(cell) ? 4 : 0);
}
int32_t ReferenceOf(const H265Cell *cell, uint32_t list) {
  return cell == nullptr ? -3 : cell->references[list];
}
int32_t MotionOf(const H265Cell *cell, uint32_t list, uint32_t coordinate) {
  return cell == nullptr ? 0 : cell->motion[list][coordinate];
}
// How its motion of a list is known.
int32_t MotionKind(const H265Cell *cell, uint32_t list) {
  if (cell == nullptr) return 4;
  if (cell->is_intra()) return 3;
  if (IsMerged(cell)) return 2;
  return cell->references[list] >= 0 ? 1 : 0;
}

}  // namespace

// The levels of a block so far, with four more columns and rows of zeros.
struct H265Model::Work {
  static constexpr uint32_t kWide = 36;

  uint32_t size = 0;
  // The size of the block and whether it is of chroma.
  uint32_t kind = 0;
  Neighbour left;
  Neighbour above;
  // In the same place: of chroma that of luma, and of the second chroma plane
  // that of the first.
  Neighbour other;

  // How the block is predicted and scanned, with its kind; and that with
  // whether it skips its transform.
  uint32_t type = 0;
  uint32_t transform = 0;
  int32_t quantizer = 0;
  int32_t mode = 0;
  // Of the blocks beside it, roughly.
  int32_t density = 0;

  std::array<uint8_t, size_t{kWide} * kWide> levels = {};
  // Which squares have any, with one more to the right and below.
  std::array<std::array<bool, 9>, 9> has = {};
  H265Spot last;
  uint32_t top = 0;
  // Of the levels so far: how many are not 0, how many are over 1, and their
  // sum.
  int32_t known = 0;
  int32_t large = 0;
  int32_t sum = 0;

  // The square that is coded: its column and row, those to the right and below,
  // and its coefficients that are not 0, in the order of coding.
  uint32_t column = 0;
  uint32_t row = 0;
  bool has_right = false;
  bool has_below = false;
  uint32_t count = 0;
  struct Coefficient {
    uint32_t column = 0;
    uint32_t row = 0;
    uint32_t spot = 0;
  };
  std::array<Coefficient, 16> coefficients = {};
  int32_t level_sum = 0;

  // Those around the coefficient that is coded.
  uint32_t x = 0;
  uint32_t y = 0;
  int32_t place = 0;
  int32_t near = 0;
  int32_t further = 0;
  int32_t furthest = 0;
  int32_t beside = 0;
  int32_t beside_left = 0;
  int32_t beside_above = 0;
  int32_t others = 0;
  int32_t same = 0;
  int32_t mean = 0;

  // What the edges of the blocks around say: by row what its coefficients make
  // at the left edge, and by column at the upper one; and what those that are
  // known make there.
  std::array<int32_t, 32> left_edge = {};
  std::array<int32_t, 32> upper_edge = {};
  std::array<int32_t, 32> left_known = {};
  std::array<int32_t, 32> upper_known = {};

  int32_t LevelAt(uint32_t column_of, uint32_t row_of) const {
    return levels[size_t{row_of} * kWide + column_of];
  }
  void Enter(uint32_t square_column, uint32_t square_row, uint32_t spot_column,
             uint32_t spot_row);
};

// Before the coefficient at this place is coded.
void H265Model::Work::Enter(uint32_t square_column, uint32_t square_row,
                            uint32_t spot_column, uint32_t spot_row) {
  x = square_column * 4 + spot_column;
  y = square_row * 4 + spot_row;
  // Every place of a small block, and rough steps in a large one.
  place =
      static_cast<int32_t>(size <= 3 ? y * 8 + x : 64 + Step(y) * 10 + Step(x));
  near = std::min(LevelAt(x + 1, y) + LevelAt(x, y + 1), 15);
  further = std::min(
      LevelAt(x + 2, y) + LevelAt(x, y + 2) + LevelAt(x + 1, y + 1), 15);
  furthest = std::min(LevelAt(x + 3, y) + LevelAt(x, y + 3) +
                          LevelAt(x + 2, y + 1) + LevelAt(x + 1, y + 2),
                      15);
  beside_left = std::min(left.LevelAt(x, y, size), 7);
  beside_above = std::min(above.LevelAt(x, y, size), 7);
  beside = Rough(left.SumAround(x, y, size) + above.SumAround(x, y, size));
  same = std::min(other.LevelAt(x, y, size), 7);
  others = Rough(other.SumAround(x, y, size));
  mean = known == 0 ? 0 : Rough(sum * 2 / known);
}

int32_t H265Model::Neighbour::LevelAt(uint32_t x, uint32_t y,
                                      uint32_t other) const {
  if (levels.empty()) return -1;
  if (size >= other) {
    x <<= size - other;
    y <<= size - other;
  } else {
    x >>= other - size;
    y >>= other - size;
  }
  return std::abs(levels[(size_t{y} << size) + x]);
}

int32_t H265Model::Neighbour::SumAround(uint32_t x, uint32_t y,
                                        uint32_t other) const {
  if (levels.empty()) return 0;
  uint32_t end = 1U << other;
  int32_t total = 0;
  for (uint32_t i = y == 0 ? 0 : y - 1; i < std::min(y + 2, end); ++i) {
    for (uint32_t j = x == 0 ? 0 : x - 1; j < std::min(x + 2, end); ++j) {
      total += LevelAt(j, i, other);
    }
  }
  return total;
}

int32_t H265Model::Neighbour::SignAt(uint32_t x, uint32_t y,
                                     uint32_t other) const {
  if (levels.empty() || size != other) return 3;
  return SignOf(levels[(size_t{y} << size) + x]);
}

uint32_t H265Model::Neighbour::LastIn(bool is_row, uint32_t other) const {
  if (levels.empty()) return kNoStep;
  uint32_t last = is_row ? row : column;
  return Step(size > other ? last >> (size - other) : last << (other - size));
}

bool H265Model::Begin(const H265ParameterSets::Slice &slice) {
  slice_type_ = static_cast<uint32_t>(slice.header.type);
  slice_quantizer_ = slice.header.quantizer;
  temporal_ = slice.header.temporal;
  chroma_ = slice.sequence.planes_chroma();
  if (slice.header.is_dependent) return picture_.IsNext(slice);
  if (!picture_.GoesOnWith(slice)) {
    size_t cells = size_t{picture_.cell_columns()} * picture_.cell_rows();
    if (cells != 0) before_.push_back(std::move(picture_));
    picture_ = {};
    size_t most =
        cells == 0 ? 0 : std::clamp<size_t>(kMostCells / cells, 1, kMostBefore);
    while (before_.size() > most) {
      // Its memory is used again.
      picture_ = std::move(before_.front());
      before_.pop_front();
    }
    if (!picture_.Begin(slice)) return false;
    levels_.clear();
    kept_.clear();
    kept_of_cells_.resize(size_t{picture_.cell_columns()} *
                          picture_.cell_rows());
    // With room for a block that reaches out of the picture.
    for (uint32_t plane = 0; plane < 3; ++plane) {
      right_edges_[plane].resize(size_t{picture_.cell_rows()} * 4 + 64);
      lower_edges_[plane].resize(size_t{picture_.cell_columns()} * 4 + 64);
    }
  }
  closest_ = nullptr;
  int64_t least = INT64_MAX;
  for (const H265Picture &other : before_) {
    int64_t distance = std::abs(int64_t{other.order()} - picture_.order());
    if (distance > least || other.cell_columns() != picture_.cell_columns() ||
        other.cell_rows() != picture_.cell_rows() ||
        other.tree() != picture_.tree()) {
      continue;
    }
    least = distance;
    closest_ = &other;
  }
  return true;
}

H265Model::Rows H265Model::RowsOf(uint32_t kind, Contexts contexts) {
  Rows rows;
  for (uint32_t context : contexts) {
    auto place = static_cast<uint32_t>(rows.count);
    rows.at[rows.count++] = coder_.Row(kind, place, context * 4 + slice_type_);
  }
  return rows;
}

bool H265Model::BitIn(const Rows &rows, uint32_t cell, bool value,
                      uint32_t kind, uint32_t set) {
  std::array<uint32_t, MixingCoder::kMostContexts> cells;
  for (size_t i = 0; i < rows.count; ++i) cells[i] = rows.at[i] + cell;
  return coder_.BitAt(value, kind, set, std::span(cells).first(rows.count));
}

bool H265Model::Bit(bool value, uint32_t kind, uint32_t set,
                    Contexts contexts) {
  std::array<uint32_t, MixingCoder::kMostContexts> all;
  size_t count = 0;
  for (uint32_t context : contexts) {
    all[count++] = context * 4 + slice_type_;
  }
  return coder_.Bit(value, kind, set, std::span(all).first(count));
}

uint32_t H265Model::Unary(uint32_t value, uint32_t most, uint32_t kind,
                          uint32_t set, Contexts contexts) {
  Rows rows;
  for (uint32_t i = 0; i < most; ++i) {
    if (i % MixingCoder::kRow == 0) {
      rows.count = 0;
      for (uint32_t context : contexts) {
        auto place = static_cast<uint32_t>(rows.count);
        rows.at[rows.count++] =
            coder_.Row(kind, place, (context * 256 + i) * 4 + slice_type_);
      }
    }
    if (!BitIn(rows, i % MixingCoder::kRow, value > i, kind, set)) return i;
  }
  return most;
}

uint32_t H265Model::Tree(uint32_t value, uint32_t bits, uint32_t kind,
                         uint32_t set, Contexts contexts) {
  // The bits so far, behind a 1; and the last of them in the same way.
  uint32_t node = 1;
  uint32_t cell = 1;
  Rows rows;
  for (uint32_t i = 0; i < bits; ++i) {
    // As many bits as fit into a row.
    if (i % 4 == 0) {
      rows.count = 0;
      for (uint32_t context : contexts) {
        auto place = static_cast<uint32_t>(rows.count);
        rows.at[rows.count++] =
            coder_.Row(kind, place, (context * 256 + node) * 4 + slice_type_);
      }
      cell = 1;
    }
    bool bit = BitIn(rows, cell, (value >> (bits - 1 - i) & 1) != 0, kind, set);
    node = node * 2 + (bit ? 1 : 0);
    cell = cell * 2 + (bit ? 1 : 0);
  }
  return node - (1U << bits);
}

const H265Cell *H265Model::Before(uint32_t x, uint32_t y) const {
  return closest_ == nullptr ? nullptr : closest_->Find(x, y);
}

H265Model::Around H265Model::AroundOf(uint32_t x, uint32_t y,
                                      uint32_t width) const {
  // One less than 0 is no place of the picture.
  return {.left = picture_.Find(x - 1, y),
          .above = picture_.Find(x, y - 1),
          .right = picture_.Find(x + width, y - 1),
          .before = Before(x, y)};
}

bool H265Model::EndOfSlice(const H265Place &place, bool value) {
  uint32_t tree = place.tree;
  bool is_last = tree + 1 == picture_.trees();
  return Bit(
      value, kEnd, is_last ? 1 : 0,
      {is_last ? 1U : 0U, (tree + 1) % picture_.columns() == 0 ? 1U : 0U});
}

uint8_t H265Model::Padding(uint8_t value) {
  return static_cast<uint8_t>(Tree(value, 8, kPadding, 0, {0}));
}

void H265Model::Samples(std::span<uint8_t> samples) {
  for (uint8_t &sample : samples) {
    sample = static_cast<uint8_t>(coder_.Bits(sample, 8));
  }
}

// What the trees to the left and above have for a plane, or for the class of
// their edges.
uint32_t H265Model::OffsetsNear(const H265Place &place, uint32_t plane) const {
  uint32_t tree = place.tree;
  uint32_t columns = picture_.columns();
  uint32_t left = 9;
  uint32_t above = 9;
  if (tree % columns != 0) left = picture_.OffsetsOf(tree - 1)[plane];
  if (tree >= columns) above = picture_.OffsetsOf(tree - columns)[plane];
  return left * 10 + above;
}

bool H265Model::MergesOffsets(const H265Place &place, bool is_above,
                              bool value) {
  uint32_t luma = OffsetsNear(place, 0);
  return Bit(value, kMergesOffsets, is_above ? 1 : 0,
             {All(is_above), All(luma, is_above),
              All(luma, OffsetsNear(place, 1), is_above)});
}

uint32_t H265Model::OffsetType(const H265Place &place, uint32_t plane,
                               uint32_t value) {
  uint32_t luma = plane == 0 ? 5 : picture_.OffsetsOf(place.tree)[0];
  return Tree(
      value, 2, kOffsetType, plane,
      {All(plane), All(OffsetsNear(place, plane), plane), All(plane, luma)});
}

uint32_t H265Model::Offset(const H265Place &, uint32_t plane, uint32_t type,
                           uint32_t number, uint32_t before, uint32_t most,
                           uint32_t value) {
  return Unary(value, most, kOffset, type,
               {All(plane > 0, type, number), All(before, number, type, 1),
                All(before, plane, number)});
}

bool H265Model::OffsetSign(const H265Place &, bool value) {
  return Bit(value, kOffsetPlace, 0, {0});
}

uint32_t H265Model::OffsetBand(const H265Place &, uint32_t plane,
                               uint32_t value) {
  return Tree(value, 5, kOffsetPlace, 1, {All(plane, 1)});
}

uint32_t H265Model::OffsetEdge(const H265Place &place, uint32_t plane,
                               uint32_t value) {
  return Tree(value, 2, kOffsetPlace, 2,
              {All(plane, 2), All(OffsetsNear(place, 3), plane, 3)});
}

bool H265Model::Split(const H265Place &place, uint32_t near, bool value) {
  uint32_t x = place.x;
  uint32_t y = place.y;
  uint32_t side = 1U << place.size;
  uint32_t depth = place.depth;
  Around around = AroundOf(x, y, side);
  auto depth_of = [](const H265Cell *cell) {
    return Of(cell, &H265Cell::depth, 5);
  };
  int32_t left = depth_of(around.left);
  int32_t above = depth_of(around.above);
  // At the other ends of the left and of the upper side.
  int32_t lower_left = depth_of(picture_.Find(x - 1, y + side - 1));
  int32_t upper_right = depth_of(picture_.Find(x + side - 1, y - 1));
  // How many quarters were split further in the picture before.
  uint32_t deeper = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const H265Cell *cell = Before(x + i % 2 * side / 2 + side / 4,
                                  y + i / 2 * side / 2 + side / 4);
    if (cell != nullptr && cell->depth > depth) ++deeper;
  }
  int32_t kind = KindOf(Before(x + side / 2, y + side / 2));
  return Bit(
      value, kSplit, depth * 4 + near,
      {All(depth, near), All(depth, left, above),
       All(depth, left, above, lower_left, upper_right),
       All(depth, depth_of(around.before), deeper), All(depth, deeper, near),
       All(depth, deeper, left, above, kind),
       All(depth, KindOf(around.left), KindOf(around.above), near),
       All(depth, near, picture_.last_quantizer),
       All(depth, depth_of(around.right), left, above),
       All(depth, Of(around.left, &H265Cell::transform, 0),
           Of(around.above, &H265Cell::transform, 0)),
       All(depth, CountOf(around.left), CountOf(around.above), near), 0});
}

bool H265Model::Lossless(const H265Place &place, bool value) {
  return Bit(value, kLossless, 0,
             {All(Of(picture_.Find(place.x - 1, place.y),
                     &H265Cell::is_lossless, 2))});
}

bool H265Model::Skipped(const H265Place &place, uint32_t near, bool value) {
  uint32_t x = place.x;
  uint32_t y = place.y;
  uint32_t side = 1U << place.size;
  uint32_t size = place.size;
  Around around = AroundOf(x, y, side);
  const H265Cell *middle = Before(x + side / 2, y + side / 2);
  int32_t left = KindOf(around.left);
  int32_t above = KindOf(around.above);
  int32_t right = KindOf(around.right);
  int32_t upper_left = KindOf(picture_.Find(x - 1, y - 1));
  int32_t lower_left = KindOf(picture_.Find(x - 1, y + side - 1));
  int32_t before = KindOf(middle);
  return Bit(value, kSkipped, near * 4 + size - 3,
             {All(near, size), All(left, above, size),
              All(KindOf(around.before), before, size),
              All(before, near, size, CountOf(middle)),
              All(left, above, right, upper_left),
              All(left, above, lower_left, right, size, before),
              All(Of(around.left, &H265Cell::depth, 5),
                  Of(around.above, &H265Cell::depth, 5), size, near),
              All(CountOf(around.left), CountOf(around.above), near),
              All(temporal_, size, near),
              All(CandidateOf(around.left), CandidateOf(around.above), near),
              All(Of(middle, &H265Cell::coding, 0), size, near, before), 0});
}

bool H265Model::Intra(const H265Place &place, bool value) {
  uint32_t size = place.size;
  Around around = AroundOf(place.x, place.y, 1U << size);
  int32_t left = KindOf(around.left);
  int32_t above = KindOf(around.above);
  int32_t before = KindOf(around.before);
  return Bit(
      value, kIntra, size - 3,
      {All(size), All(left, above), All(left, above, size), All(before, size),
       All(before, left, above), All(KindOf(around.right), left, above, 1), 0});
}

H265Shape H265Model::Shape(const H265Place &place, bool, bool,
                           H265Shape value) {
  uint32_t size = place.size;
  Around around = AroundOf(place.x, place.y, 1U << size);
  auto shape_of = [](const H265Cell *cell) {
    return Of(cell, &H265Cell::shape, 9);
  };
  uint32_t shapes = All(shape_of(around.left), shape_of(around.above), size);
  uint32_t before = All(shape_of(around.before), KindOf(around.before), size);
  if (place.is_intra) {
    bool is_quartered =
        Bit(value != H265Shape::kWhole, kShape, 8 + size - 3,
            {All(size, 1), shapes,
             All(Of(around.left, &H265Cell::depth, 5),
                 Of(around.above, &H265Cell::depth, 5), size),
             All(Of(around.left, &H265Cell::transform, 0),
                 Of(around.above, &H265Cell::transform, 0), size, 1),
             before});
    return is_quartered ? H265Shape::kQuarters : H265Shape::kWhole;
  }
  return static_cast<H265Shape>(Tree(
      static_cast<uint32_t>(value), 3, kShape, size - 3,
      {All(size, 0), shapes,
       All(Of(around.left, &H265Cell::coding, 9),
           Of(around.above, &H265Cell::coding, 9), size),
       before, All(Of(around.before, &H265Cell::coding, 9), size),
       All(CandidateOf(around.left), CandidateOf(around.above), size), 0}));
}

bool H265Model::HasSamples(const H265Place &, bool value) {
  return Bit(value, kLossless, 1, {1});
}

bool H265Model::IsForeseen(const H265Place &place, uint32_t number,
                           bool value) {
  bool is_quartered = place.shape == H265Shape::kQuarters;
  uint32_t size = place.size;
  uint32_t half = is_quartered ? (1U << size) / 2 : 0;
  Around around =
      AroundOf(place.x + number % 2 * half, place.y + number / 2 * half, 1);
  int32_t left = ModeOf(around.left);
  int32_t above = ModeOf(around.above);
  return Bit(
      value, kIsForeseen, size - 3 + (is_quartered ? 4 : 0),
      {All(size, is_quartered), All(left, above),
       All(left == above, left < 2, above < 2, size, left == 40, above == 40),
       All(number, is_quartered, size), All(left, 1), All(above, 2), 0});
}

uint32_t H265Model::ForeseenMode(const H265Place &place, const Modes &foreseen,
                                 uint32_t value) {
  return Unary(value, 2, kForeseenMode, 0,
               {All(place.size, place.shape), All(foreseen[0], foreseen[1]),
                All(foreseen[0], foreseen[1], place.size), All(foreseen[0]),
                All(foreseen[2], foreseen[1] < 2)});
}

uint32_t H265Model::OtherMode(const H265Place &place, uint32_t number,
                              const Modes &foreseen, uint32_t value) {
  uint32_t half =
      place.shape == H265Shape::kQuarters ? (1U << place.size) / 2 : 0;
  uint32_t x = place.x + number % 2 * half;
  uint32_t y = place.y + number / 2 * half;
  int32_t left = ModeOf(picture_.Find(x - 1, y));
  int32_t above = ModeOf(picture_.Find(x, y - 1));
  return Tree(value, 5, kOtherMode, number,
              {All(place.size), All(left, 1), All(above, 2), All(left, above),
               All(foreseen[0], foreseen[1], foreseen[2]),
               All(ModeOf(picture_.Find(x - 1, y - 1)), 4), 0});
}

uint32_t H265Model::ChromaMode(const H265Place &place, uint32_t luma,
                               uint32_t value) {
  uint32_t size = place.size;
  // 4, that of luma, is the likeliest.
  return 4 -
         Unary(4 - value, 4, kChromaMode, size - 3,
               {All(luma), All(size, place.shape), All(luma, size, place.shape),
                All(KindOf(picture_.Find(place.x - 1, place.y)),
                    KindOf(picture_.Find(place.x, place.y - 1)), 1),
                0});
}

bool H265Model::Merges(const H265Place &place, const H265Part &part,
                       bool value) {
  Around around = AroundOf(part.x, part.y, part.width);
  uint32_t size = place.size;
  uint32_t area = part.width * 128 + part.height;
  bool left = IsMerged(around.left);
  bool above = IsMerged(around.above);
  bool before = IsMerged(around.before);
  // Whether the first part of the block does.
  uint32_t first = part.number == 0                           ? 2
                   : IsMerged(&picture_.At(place.x, place.y)) ? 1
                                                              : 0;
  return Bit(value, kMerges, first * 4 + size - 3,
             {All(size, place.shape), All(area, part.number, first),
              All(left, above, area),
              All(KindOf(around.left), KindOf(around.above), size, first),
              All(CandidateOf(around.before), KindOf(around.before), size),
              All(left, above, before, first), 0});
}

uint32_t H265Model::Candidate(const H265Place &place, const H265Part &part,
                              uint32_t most, uint32_t value) {
  Around around = AroundOf(part.x, part.y, part.width);
  uint32_t size = place.size;
  bool is_skipped = picture_.At(part.x, part.y).kind == H265Kind::kSkipped;
  int32_t left = CandidateOf(around.left);
  int32_t above = CandidateOf(around.above);
  return Unary(
      value, most, kCandidate, (is_skipped ? 4 : 0) + size - 3,
      {All(is_skipped, size), All(left, above, is_skipped), All(left, 1, size),
       All(above, 2, size), All(part.number, place.shape, size),
       All(CandidateOf(around.right), left, above),
       All(CandidateOf(around.before), is_skipped),
       All(KindOf(around.left), KindOf(around.above), is_skipped, 5), 0});
}

uint32_t H265Model::Lists(const H265Place &place, const H265Part &part,
                          bool may_be_both, uint32_t value) {
  Around around = AroundOf(part.x, part.y, part.width);
  int32_t left = ListsOf(around.left);
  int32_t above = ListsOf(around.above);
  int32_t before = ListsOf(around.before);
  int32_t first =
      part.number == 0 ? 9 : ListsOf(&picture_.At(place.x, place.y));
  return Tree(value, 2, kLists, place.depth + (may_be_both ? 4 : 0),
              {All(may_be_both, place.depth), All(left, above, may_be_both),
               All(before, may_be_both), All(first, place.shape, may_be_both),
               All(left, above, before), All(part.width, part.height), 0});
}

uint32_t H265Model::Reference(const H265Place &place, const H265Part &part,
                              uint32_t most, uint32_t value) {
  Around around = AroundOf(part.x, part.y, part.width);
  uint32_t list = part.list;
  int32_t left = ReferenceOf(around.left, list);
  int32_t above = ReferenceOf(around.above, list);
  int32_t first =
      part.number == 0 ? 20 : ReferenceOf(&picture_.At(place.x, place.y), list);
  return Unary(value, most, kReference, list * 4 + place.size - 3,
               {All(list, most), All(left, above, list),
                All(left, above, ReferenceOf(around.right, list), list),
                All(ReferenceOf(around.before, list), list),
                All(first, place.shape, list),
                All(list == 0 ? 20 : part.references[0], left, above),
                All(place.size, place.shape, list), 0});
}

bool H265Model::Predictor(const H265Place &place, const H265Part &part,
                          bool value) {
  uint32_t list = part.list;
  return Bit(
      value, kPredictor, list,
      {All(list), All(Rough(part.motion[list][0]), Rough(part.motion[list][1])),
       All(place.size, place.shape, part.number),
       All(ListsOf(picture_.Find(part.x - 1, part.y)),
           ListsOf(picture_.Find(part.x, part.y - 1)))});
}

std::array<int32_t, 2> H265Model::Motion(const H265Place &place,
                                         const H265Part &part,
                                         std::array<int32_t, 2> value) {
  Around around = AroundOf(part.x, part.y, part.width);
  const H265Cell *first =
      part.number == 0 ? nullptr : &picture_.At(place.x, place.y);
  uint32_t list = part.list;
  int32_t reference = part.references[list];
  bool has_both = part.references[0] >= 0 && part.references[1] >= 0;
  uint32_t area = part.width * 128 + part.height;
  std::array<int32_t, 2> result = {};
  for (uint32_t i = 0; i < 2; ++i) {
    int32_t left = MotionOf(around.left, list, i);
    int32_t above = MotionOf(around.above, list, i);
    int32_t before = MotionOf(around.before, list, i);
    int32_t of_first = MotionOf(first, list, i);
    // That of the first list, and of the first coordinate.
    int32_t of_other = list == 0 ? 0 : part.motion[0][i];
    int32_t across = i == 0 ? 0 : result[0];
    int32_t near = Rough(std::abs(left) + std::abs(above));
    int32_t step = i == 0 ? 20 : Rough(across);
    uint32_t size = h264_measures::Magnitude(value[i]);
    uint32_t bits =
        Unary(static_cast<uint32_t>(std::bit_width(size)), 16, kMotionSize + i,
              static_cast<uint32_t>(std::min(near, 7)) +
                  (i == 1 && across == 0 ? 8 : 0),
              {All(near), All(near, step), All(Rough(left), Rough(above)),
               All(area, step), All(reference, near, list),
               All(Rough(before), step), All(Rough(of_other), list, step),
               All(MotionKind(around.left, list),
                   MotionKind(around.above, list), step, place.size),
               All(Rough(of_first), part.number, step),
               All(Rough(MotionOf(around.right, list, i)), near, step),
               All(reference, has_both, temporal_, step), 0});
    if (bits == 0) continue;
    uint32_t read = 1;
    for (uint32_t j = bits - 1; j-- > 0;) {
      bool bit = (size >> j & 1) != 0;
      // Little can be known of the lower ones.
      if (j + 3 >= bits) {
        bit = Bit(bit, kMotionBits + i, std::min(bits, 15U),
                  {All(bits, read), All(bits, read, near),
                   All(bits, read, step), All(bits, read, reference, list)});
      } else {
        bit = coder_.PlainBit(bit);
      }
      read = read * 2 + (bit ? 1 : 0);
    }
    bool is_negative = Bit(
        value[i] < 0, kMotionSign + i, 0,
        {All(RoughWithSign(left), RoughWithSign(above)),
         All(RoughWithSign(across), i), All(RoughWithSign(of_other), list),
         All(RoughWithSign(before)), All(RoughWithSign(of_first), place.shape),
         All(list, reference, has_both)});
    result[i] = static_cast<int32_t>(read);
    if (is_negative) result[i] = -result[i];
  }
  return result;
}

bool H265Model::HasResidual(const H265Place &place, bool value) {
  uint32_t size = place.size;
  Around around = AroundOf(place.x, place.y, 1U << size);
  const H265Cell &cell = picture_.At(place.x, place.y);
  int32_t left = CountOf(around.left);
  int32_t above = CountOf(around.above);
  return Bit(value, kHasResidual, size - 3,
             {All(size, place.shape), All(left, above), All(left, above, size),
              All(Of(around.before, &H265Cell::count, 0) > 0,
                  KindOf(around.before), size),
              All(KindOf(around.left), KindOf(around.above), size),
              All(cell.candidate, place.shape),
              All(Rough(cell.motion[0][0]), Rough(cell.motion[0][1]), size),
              All(temporal_, size), 0});
}

bool H265Model::SplitTransform(const H265Place &place,
                               const H265Transform &transform, bool value) {
  uint32_t size = transform.size;
  bool is_intra = place.is_intra;
  Around around = AroundOf(transform.x, transform.y, 1U << size);
  const H265Cell &cell = picture_.At(transform.x, transform.y);
  int32_t left = Of(around.left, &H265Cell::transform, 0);
  int32_t above = Of(around.above, &H265Cell::transform, 0);
  return Bit(value, kSplitTransform, size - 2 + (is_intra ? 4 : 0),
             {All(size, transform.depth, is_intra), All(left, above, size),
              All(left, above, size, is_intra, transform.depth),
              All(Of(around.before, &H265Cell::transform, 0), size, is_intra),
              All(place.shape, place.size, size),
              All(CountOf(around.left), CountOf(around.above), size),
              All(is_intra ? cell.mode : 40 + cell.candidate, size),
              All(Rough(cell.motion[0][0]), Rough(cell.motion[0][1]), size),
              All(place.quantizer, size, is_intra), 0});
}

bool H265Model::HasChroma(const H265Place &place,
                          const H265Transform &transform, uint32_t plane,
                          uint32_t half, std::array<uint32_t, 2> others,
                          bool value) {
  uint32_t size = transform.size;
  bool is_intra = place.is_intra;
  Around around = AroundOf(transform.x, transform.y, 1U << size);
  int32_t left = Has(around.left, plane);
  int32_t above = Has(around.above, plane);
  // What the first chroma plane has here.
  uint32_t first = plane == 2 ? others[0] : 4;
  uint32_t mode = is_intra ? place.chroma_modes[0]
                           : 50 + static_cast<uint32_t>(place.shape);
  return Bit(value, kHasChroma,
             transform.depth % 4 + (plane == 2 ? 4 : 0) +
                 (plane == 2 && first != 0 ? 8 : 0),
             {All(transform.depth, plane, first, half, others[1]),
              All(left, above, plane, first),
              All(left, above, size, is_intra, plane, first),
              All(Has(around.before, plane), size, plane, first),
              All(place.quantizer, size, plane), All(mode, plane, first),
              All(CountOf(around.left), CountOf(around.above), plane, first),
              All(picture_.At(transform.x, transform.y).candidate, place.size,
                  size, plane, first),
              All(place.size, size, is_intra, plane, first), 0});
}

bool H265Model::HasLuma(const H265Place &place, const H265Transform &transform,
                        uint32_t chroma, bool value) {
  uint32_t x = transform.x;
  uint32_t y = transform.y;
  uint32_t size = transform.size;
  bool is_intra = place.is_intra;
  Around around = AroundOf(x, y, 1U << size);
  const H265Cell &cell = picture_.At(x, y);
  int32_t left = Has(around.left, 0);
  int32_t above = Has(around.above, 0);
  int32_t left_count = CountOf(around.left);
  int32_t above_count = CountOf(around.above);
  uint32_t mode =
      is_intra ? cell.mode : 50 + static_cast<uint32_t>(place.shape);
  return Bit(
      value, kHasLuma,
      (transform.depth > 0 ? 1 : 0) + (is_intra ? 2 : 0) +
          (chroma != 0 ? 4 : 0),
      {All(transform.depth, size, chroma), All(left, above, chroma, size),
       All(left_count, above_count, is_intra),
       All(left_count, above_count, size, transform.depth, is_intra),
       All(Has(around.before, 0), size, chroma), All(mode, size),
       All(cell.candidate, size, chroma), All(place.quantizer, size, is_intra),
       All(left, above, Has(around.right, 0),
           Has(picture_.Find(x - 1, y - 1), 0), size, chroma),
       0});
}

int32_t H265Model::QuantizerChange(const H265Place &place, int32_t value) {
  constexpr int32_t kNone = 99;
  Around around = AroundOf(place.x, place.y, 1U << place.size);
  auto change_of = [&](const H265Cell *cell) {
    return Of(cell, &H265Cell::quantizer, kNone) - place.foreseen_quantizer;
  };
  int32_t left = change_of(around.left);
  int32_t above = change_of(around.above);
  int32_t before = around.before == nullptr ? kNone : change_of(around.before);
  int32_t so_far = place.foreseen_quantizer - slice_quantizer_;
  // 0, 1, -1, 2 and so on.
  uint32_t number = value > 0 ? 2 * static_cast<uint32_t>(value) - 1
                              : 2 * h264_measures::Magnitude(value);
  number = Unary(
      number, 130, kQuantizerChange, place.size - 3,
      {All(0), All(left, 1), All(above, 2), All(left, above), All(before, 3),
       All(last_change_, 4), All(so_far, 5), All(place.size, place.is_intra),
       All(before, so_far), All(left + above, last_change_), 0});
  auto half = static_cast<int32_t>((number + 1) / 2);
  last_change_ = number % 2 == 1 ? half : -half;
  return last_change_;
}

bool H265Model::ChangesChromaQuantizer(const H265Place &, bool value) {
  return Bit(value, kChromaQuantizer, 0, {0});
}

uint32_t H265Model::ChromaQuantizer(const H265Place &, uint32_t most,
                                    uint32_t value) {
  return Unary(value, most, kChromaQuantizer, 1, {1});
}

H265Model::Neighbour H265Model::NeighbourOf(uint32_t plane, uint32_t x,
                                            uint32_t y) const {
  Neighbour neighbour;
  const H265Cell *cell = picture_.Find(x, y);
  if (cell == nullptr) return neighbour;
  neighbour.count = 0;
  if ((cell->has >> plane & 1) == 0) return neighbour;
  const Kept &kept = kept_[kept_of_cells_[picture_.CellAt(x, y)][plane]];
  neighbour.levels =
      std::span(levels_).subspan(kept.at, size_t{1} << (2 * kept.size));
  neighbour.size = kept.size;
  neighbour.column = kept.column;
  neighbour.row = kept.row;
  neighbour.sum = kept.sum;
  neighbour.count = kept.count;
  return neighbour;
}

void H265Model::SkipsTransform(const H265Place &place, H265Block &block,
                               Work &work) {
  uint32_t is_chroma = block.plane != 0 ? 1 : 0;
  if (block.may_skip_transform) {
    block.skips_transform =
        Bit(block.skips_transform, kSkipsTransform,
            is_chroma * 2 + (place.is_intra ? 1 : 0),
            {All(is_chroma, place.is_intra), All(work.type),
             All(work.mode, is_chroma), All(work.density, is_chroma),
             All(is_chroma, last_skips_),
             All(work.quantizer, is_chroma, place.is_intra)});
    last_skips_ = last_skips_ * 2 % 16 + (block.skips_transform ? 1 : 0);
  }
  work.transform = work.type * 2 + (block.skips_transform ? 1 : 0);
}

H265Spot H265Model::Last(const H265Block &block, Work &work, H265Spot value) {
  const Neighbour &left = work.left;
  const Neighbour &above = work.above;
  const Neighbour &other = work.other;
  uint32_t type = work.transform;
  int32_t counts =
      Rough(std::max(left.count, 0)) * 12 + Rough(std::max(above.count, 0));
  int32_t other_sum = other.levels.empty() ? 20 : Rough(other.sum);
  std::array<uint32_t, 2> places = {value.column, value.row};
  // The prefix of the column.
  uint32_t first = 15;
  for (uint32_t i = 0; i < 2; ++i) {
    bool is_row = i == 1;
    uint32_t prefix = Tree(
        H265PlacePrefix(places[i]), 4,
        (is_row ? kLastRow : kLastColumn) + work.kind,
        static_cast<uint32_t>(std::min(work.density, 15)),
        {All(type, first), All(type, work.density, first), All(type, counts),
         All(type, work.quantizer, first), All(type, work.mode),
         All(type, other_sum, first, other.LastIn(is_row, work.size)),
         All(type, left.LastIn(is_row, work.size),
             above.LastIn(is_row, work.size), first),
         All(type, block.number, first), All(type, work.mode, first),
         All(type, left.size, above.size, work.density), 0});
    first = prefix;
    uint32_t place = prefix;
    if (prefix >= 4) {
      uint32_t bits = prefix / 2 - 1;
      place = 2 + prefix % 2;
      // Those bits that were read, behind a 1.
      uint32_t node = 0;
      for (uint32_t j = bits; j-- > 0;) {
        bool bit = Bit((places[i] >> j & 1) != 0, kRest, 4 + i,
                       {All(prefix, j, node, work.kind, i),
                        All(prefix, j, node, i, block.is_intra)});
        node = node * 2 + (bit ? 1 : 0);
        place = place * 2 + (bit ? 1 : 0);
      }
    }
    places[i] = std::min(place, (1U << work.size) - 1);
  }
  return SpotOfH265Block(block, places[0], places[1]);
}

bool H265Model::HasSquare(const H265Block &block, const Work &work,
                          uint32_t number, bool value) {
  uint32_t column = work.column;
  uint32_t row = work.row;
  uint32_t right = work.has_right ? 1 : 0;
  uint32_t below = work.has_below ? 1 : 0;
  uint32_t type = work.type;
  // The levels next to its right side and below it.
  int32_t beside_right = 0;
  int32_t beside_below = 0;
  // Some in the same place of the blocks around.
  int32_t around = 0;
  int32_t others = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    beside_right += work.LevelAt(column * 4 + 4, row * 4 + i);
    beside_below += work.LevelAt(column * 4 + i, row * 4 + 4);
    uint32_t x = column * 4 + (i * 5) % 4;
    uint32_t y = row * 4 + (i * 5) / 4;
    around += std::max(work.left.LevelAt(x, y, work.size), 0) +
              std::max(work.above.LevelAt(x, y, work.size), 0);
    others += std::max(work.other.LevelAt(x, y, work.size), 0);
  }
  uint32_t place = row * 8 + column;
  return Bit(
      value, kHasSquare + work.kind, right + below,
      {All(type, right, below),
       All(type, right, below, work.has[row + 1][column + 1]), All(type, place),
       All(type, std::min(beside_right, 9), std::min(beside_below, 9)),
       All(type, place, right + below), All(type, Rough(around), right, below),
       All(type, Rough(others), block.plane, right, below),
       All(type, work.top - number, number),
       All(type, work.quantizer, right + below),
       All(type, work.density, number), All(type, work.mode, column, row),
       All(type,
           Rough(work.known * 4 / static_cast<int32_t>(work.top - number + 1)),
           12)});
}

bool H265Model::IsNotZero(const Work &work, uint32_t square, uint32_t spot,
                          bool must, bool value) {
  if (must) return true;
  uint32_t type = work.transform;
  auto place = static_cast<int32_t>(type) * 256 + work.place;
  uint32_t diagonal = std::min(work.x + work.y, 15U);
  int32_t few = std::min(work.near + work.further, 7);
  uint32_t end = work.top > 0 ? 16 + work.top / 4 : work.last.number;
  auto set =
      static_cast<uint32_t>(std::min(work.near + (work.further + 1) / 2, 15));
  return Bit(
      value, kNotZero + work.kind, set,
      {All(place), All(type, work.near, work.further, diagonal),
       All(place, work.beside_left, work.beside_above),
       All(place, work.same, std::min(work.near, 3), work.others),
       All(place, work.quantizer), All(place, end),
       All(type, std::min(work.large, 7), Rough(work.known), diagonal),
       All(place, few, std::min(work.furthest, 3)),
       All(type, work.beside, few, work.others),
       All(type, spot, work.has_right, work.has_below, work.count),
       All(work.type, 2 * work.near + work.further, work.furthest, work.mode),
       All(place, work.density, square == 0)});
}

uint32_t H265Model::Level(Work &work, uint32_t value) {
  uint32_t type = work.transform;
  uint32_t kind = work.kind;
  auto place = static_cast<int32_t>(type) * 256 + work.place;
  uint32_t diagonal = std::min(work.x + work.y, 15U);
  Rows rows = RowsOf(
      kOverOne + kind,
      {All(place), All(type, work.near, work.further),
       All(type, work.mean, std::min(work.known, 7)),
       All(place, std::min(work.beside_left + work.beside_above, 8)),
       All(type, work.beside, work.near),
       All(type, work.same, work.others, work.near), All(place, work.quantizer),
       All(type, std::min(work.large, 7), Rough(work.known)),
       All(type, work.density, work.mean),
       All(type, work.near + work.further, work.furthest),
       All(type, work.mode, work.near),
       All(type, diagonal, std::min(work.near + work.further, 7))});
  auto set =
      static_cast<uint32_t>(std::min(work.near + (work.further + 1) / 2, 15));
  uint32_t level = 1;
  while (level < kMostUnary) {
    uint32_t which = level == 1 ? kOverOne : level == 2 ? kOverTwo : kLarger;
    if (!BitIn(rows, level, value > level, which + kind, set)) return level;
    ++level;
  }
  // How many bits the rest has, and those.
  uint32_t rest = value - kMostUnary + 1;
  uint32_t bits =
      Unary(static_cast<uint32_t>(std::bit_width(rest)) - 1, 17, kRest,
            kind >= 4 ? 1 : 0,
            {All(work.type), All(work.mean, 1), All(work.near, work.further)});
  rest = 1U << bits | coder_.Bits(rest, bits);
  return kMostUnary - 1 + rest;
}

void H265Model::Signs(const H265Block &block, Work &work,
                      std::span<int32_t> values) {
  bool reads = coder_.reads();
  const Wave &wave = WaveOf(block);
  uint32_t size = work.size;
  uint32_t side = 1U << size;
  uint32_t count = work.count;
  uint32_t kind = work.kind;
  uint32_t is_chroma = block.plane != 0 ? 1 : 0;
  bool hides =
      block.hides_signs &&
      work.coefficients[0].spot - work.coefficients[count - 1].spot > 3;
  auto sign_at = [&](uint32_t x, uint32_t y) {
    return x < side && y < side ? SignOf(values[(size_t{y} << size) + x]) : 0;
  };
  // How much of what an edge says is still missing, in the measure of the
  // coefficient.
  auto missing = [](int32_t wanted, int32_t known, int32_t strength) {
    return std::clamp((wanted - known) * 4 / strength, -4000, 4000);
  };
  for (uint32_t i = 0; i < count; ++i) {
    auto [x, y, spot] = work.coefficients[i];
    int32_t &value = values[(size_t{y} << size) + x];
    bool is_negative = value < 0;
    if (hides && i + 1 == count) {
      is_negative = work.level_sum % 2 == 1;
    } else {
      int32_t level = work.LevelAt(x, y);
      int32_t rough = std::min(level, 3);
      int32_t left = work.left.SignAt(x, y, size);
      int32_t above = work.above.SignAt(x, y, size);
      int32_t other = work.other.SignAt(x, y, size);
      int32_t by_left =
          missing(work.left_edge[y], work.left_known[y], wave[x][0]);
      int32_t by_above =
          missing(work.upper_edge[x], work.upper_known[x], wave[y][0]);
      int32_t right_1 = sign_at(x + 1, y);
      int32_t below_1 = sign_at(x, y + 1);
      int32_t right_2 = sign_at(x + 2, y);
      int32_t below_2 = sign_at(x, y + 2);
      is_negative =
          Bit(is_negative, kSign + kind,
              static_cast<uint32_t>(std::min(level - 1, 7)) +
                  (block.plane == 2 ? 8 : 0),
              {All(is_chroma, other, rough, block.plane),
               All(left, above, std::min(x, 3U), std::min(y, 3U), kind),
               All(left, above, other, x == 0, y == 0, is_chroma),
               All(work.mode, x * 32 + y, kind), All(above, x, y == 0, kind, 1),
               All(left, y, x == 0, kind, 2),
               All(RoughWithSign(by_left), std::min(x, 2U), rough),
               All(RoughWithSign(by_above), std::min(y, 2U), rough),
               All(RoughWithSign(by_left), RoughWithSign(by_above), is_chroma),
               All(RoughWithSign(by_left + by_above), rough, kind),
               All(right_1, below_1, right_2, below_2, x, y, kind),
               All(right_1, below_1, right_2, below_2, work.mode,
                   std::min(x, 2U), std::min(y, 2U))});
    }
    if (reads && is_negative) value = -value;
    work.left_known[y] += value * wave[x][0];
    work.upper_known[x] += value * wave[y][0];
  }
}

void H265Model::ForeseeEdges(const H265Block &block, Work &work) const {
  if (block.skips_transform) return;
  uint32_t side = 1U << work.size;
  bool is_narrow = block.plane != 0 && chroma_ != 3;
  bool is_low = block.plane != 0 && chroma_ == 1;
  // Its first sample, in its plane.
  uint32_t left = block.x >> (is_narrow ? 1 : 0);
  uint32_t top = block.y >> (is_low ? 1 : 0);
  auto has = [&](uint32_t x, uint32_t y) {
    const H265Cell *cell = picture_.Find(x, y);
    return cell != nullptr && (cell->has >> block.plane & 1) != 0;
  };
  std::array<int32_t, 32> beside = {};
  std::array<int32_t, 32> above = {};
  bool has_beside = false;
  bool has_above = false;
  for (uint32_t i = 0; i < side; i += 4) {
    if (has(block.x - 1, block.y + (i << (is_low ? 1 : 0)))) {
      has_beside = true;
      for (uint32_t j = i; j < i + 4; ++j) {
        beside[j] = right_edges_[block.plane][top + j];
      }
    }
    if (has(block.x + (i << (is_narrow ? 1 : 0)), block.y - 1)) {
      has_above = true;
      for (uint32_t j = i; j < i + 4; ++j) {
        above[j] = lower_edges_[block.plane][left + j];
      }
    }
  }
  const Wave &wave = WaveOf(block);
  auto transform = [&](const std::array<int32_t, 32> &samples,
                       std::array<int32_t, 32> &result) {
    for (uint32_t i = 0; i < side; ++i) {
      int32_t total = 0;
      for (uint32_t j = 0; j < side; ++j) total += samples[j] * wave[i][j];
      result[i] = total >> 8;
    }
  };
  if (has_beside) transform(beside, work.left_edge);
  if (has_above) transform(above, work.upper_edge);
}

void H265Model::KeepEdges(const H265Block &block,
                          std::span<const int32_t> values) {
  uint32_t size = block.size;
  uint32_t side = 1U << size;
  const Wave &wave = WaveOf(block);
  // Of each row its last sample, and of each column.
  std::array<int32_t, 32> rows = {};
  std::array<int32_t, 32> columns = {};
  for (uint32_t y = 0; y < side; ++y) {
    for (uint32_t x = 0; x < side; ++x) {
      int32_t value = values[(size_t{y} << size) + x];
      if (value == 0) continue;
      value = std::clamp(value, -2000, 2000);
      if (!block.skips_transform) {
        rows[y] += value * wave[x][side - 1];
        columns[x] += value * wave[y][side - 1];
      } else {
        if (x == side - 1) rows[y] = value * 256;
        if (y == side - 1) columns[x] = value * 256;
      }
    }
  }
  uint32_t left = block.x >> (block.plane != 0 && chroma_ != 3 ? 1 : 0);
  uint32_t top = block.y >> (block.plane != 0 && chroma_ == 1 ? 1 : 0);
  auto keep = [&](const std::array<int32_t, 32> &coefficients, uint32_t from,
                  std::vector<int32_t> &edges) {
    for (uint32_t i = 0; i < side; ++i) {
      int64_t total = 0;
      if (block.skips_transform) {
        total = coefficients[i];
      } else {
        for (uint32_t j = 0; j < side; ++j) {
          total += int64_t{coefficients[j]} * wave[j][i];
        }
        total >>= 8;
      }
      edges[from + i] =
          static_cast<int32_t>(std::clamp(total, -kMostEdge, kMostEdge));
    }
  };
  keep(rows, top, right_edges_[block.plane]);
  keep(columns, left, lower_edges_[block.plane]);
}

void H265Model::Keep(const H265Block &block, std::span<const int32_t> values) {
  auto number = static_cast<uint32_t>(kept_.size());
  Kept &kept = kept_.emplace_back();
  kept.at = levels_.size();
  kept.size = block.size;
  uint32_t side = 1U << block.size;
  for (uint32_t y = 0; y < side; ++y) {
    for (uint32_t x = 0; x < side; ++x) {
      int32_t level =
          std::clamp(values[(size_t{y} << block.size) + x], -127, 127);
      levels_.push_back(static_cast<int8_t>(level));
      if (level == 0) continue;
      kept.sum += std::abs(level);
      ++kept.count;
      kept.column = std::max(kept.column, x);
      kept.row = y;
    }
  }
  // In samples of luma.
  uint32_t width = side << (block.plane != 0 && chroma_ != 3 ? 1 : 0);
  uint32_t height = side << (block.plane != 0 && chroma_ == 1 ? 1 : 0);
  uint32_t end_column =
      std::min((block.x + width) / 4, picture_.cell_columns());
  uint32_t end_row = std::min((block.y + height) / 4, picture_.cell_rows());
  for (uint32_t row = block.y / 4; row < end_row; ++row) {
    for (uint32_t column = block.x / 4; column < end_column; ++column) {
      kept_of_cells_[size_t{row} * picture_.cell_columns() + column]
                    [block.plane] = number;
    }
  }
}

void H265Model::Coefficients(const H265Place &place, H265Block &block,
                             std::span<int32_t> values) {
  bool reads = coder_.reads();
  uint32_t size = block.size;
  Work work;
  work.size = size;
  work.kind = size - 2 + (block.plane != 0 ? 4 : 0);
  work.left = NeighbourOf(block.plane, block.x - 1, block.y);
  work.above = NeighbourOf(block.plane, block.x, block.y - 1);
  if (block.plane == 2) work.other = NeighbourOf(1, block.x, block.y);
  if (block.plane != 0 && work.other.levels.empty()) {
    work.other = NeighbourOf(0, block.x, block.y);
  }
  const H265Cell &cell = picture_.At(block.x, block.y);
  work.density = Rough(((work.left.sum + work.above.sum) * 16) >> (size + 2));
  work.type = (work.kind * 4 + (block.is_intra ? 1 + block.scan : 0)) * 2 +
              (slice_type_ == 2 ? 1 : 0);
  work.quantizer = (place.quantizer + 64) / 2;
  work.mode = block.is_intra ? static_cast<int32_t>(block.mode)
                             : 40 + cell.shape * 2 + (IsMerged(&cell) ? 1 : 0);
  SkipsTransform(place, block, work);
  if (!reads) work.last = LastOfH265Block(block, values);
  work.last = Last(block, work, work.last);
  work.top = work.last.number / 16;
  ForeseeEdges(block, work);

  const H265Scan &squares = kH265Scans[block.scan][size - 2];
  const H265Scan &spots = kH265Scans[block.scan][2];
  for (uint32_t i = work.top + 1; i-- > 0;) {
    uint32_t column = squares.columns[i];
    uint32_t row = squares.rows[i];
    work.column = column;
    work.row = row;
    work.has_right = work.has[row][column + 1];
    work.has_below = work.has[row + 1][column];
    auto value_at = [&](uint32_t spot) -> int32_t & {
      return values[(size_t{row * 4U + spots.rows[spot]} << size) + column * 4 +
                    spots.columns[spot]];
    };
    bool is_coded = true;
    // Whether one of them must be, since the square says that it has any.
    bool has_none = false;
    if (i < work.top && i > 0) {
      is_coded = false;
      for (uint32_t j = 0; j < 16; ++j) is_coded |= value_at(j) != 0;
      is_coded = HasSquare(block, work, i, is_coded);
      has_none = true;
    }
    work.has[row][column] = is_coded;
    if (!is_coded) continue;
    work.count = 0;
    work.level_sum = 0;
    for (uint32_t j = i == work.top ? work.last.number % 16 + 1 : 16;
         j-- > 0;) {
      int32_t &value = value_at(j);
      bool is_last = i == work.top && j == work.last.number % 16;
      bool must = is_last || (j == 0 && has_none);
      work.Enter(column, row, spots.columns[j], spots.rows[j]);
      if (!IsNotZero(work, i, j, must, value != 0)) continue;
      has_none = false;
      auto level =
          static_cast<int32_t>(Level(work, h264_measures::Magnitude(value)));
      if (reads) value = level;
      work.levels[size_t{work.y} * Work::kWide + work.x] =
          static_cast<uint8_t>(std::min(level, 15));
      work.coefficients[work.count++] = {
          .column = work.x, .row = work.y, .spot = j};
      work.level_sum += level;
      ++work.known;
      if (level > 1) ++work.large;
      work.sum += std::min(level, 255);
    }
    if (work.count > 0) Signs(block, work, values);
  }
  KeepEdges(block, values);
  Keep(block, values);
}

}  // namespace refold
