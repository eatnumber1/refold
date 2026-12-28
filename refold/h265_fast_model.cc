// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_fast_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>

#include "refold/fast_step.h"
#include "refold/h264_measures.h"
#include "refold/h265_around.h"
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"

namespace refold {
namespace {

using h264_measures::All;
using h264_measures::Rough;
using h264_measures::RoughWithSign;
using h265_measures::CandidateOf;
using h265_measures::CountOf;
using h265_measures::Has;
using h265_measures::IsMerged;
using h265_measures::KindOf;
using h265_measures::ListsOf;
using h265_measures::ModeOf;
using h265_measures::MotionKind;
using h265_measures::MotionOf;
using h265_measures::Of;
using h265_measures::ReferenceOf;

// Kinds of choices.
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
  // Each of these two is one for each coordinate.
  kMotionSize,
  kMotionSign = kMotionSize + 2,
  kPredictor = kMotionSign + 2,
  kHasResidual,
  kSplitTransform,
  kHasLuma,
  kHasChroma,
  kQuantizerChange,
  kChromaQuantizer,
  kSkipsTransform,
  // One for the column and one for the row.
  kLast,
  kHasSquare = kLast + 2,
  kEndOfKinds,
};
static_assert(kEndOfKinds <= H265FastModel<true>::kKinds);

// Rough steps of the 32 columns or rows of a block.
constexpr uint32_t Step(uint32_t place) {
  if (place < 4) return place;
  if (place < 8) return place < 6 ? 4 : 5;
  return place < 12 ? 6 : place < 16 ? 7 : place < 24 ? 8 : 9;
}
constexpr uint32_t kNoStep = 11;

// A step for each number below kCount: how many of `ends` it is not below.
template <size_t kCount, size_t kEnds>
constexpr std::array<uint8_t, kCount> StepsOf(
    const std::array<uint32_t, kEnds> &ends) {
  std::array<uint8_t, kCount> steps = {};
  for (uint32_t i = 0; i < kCount; ++i) {
    steps[i] = static_cast<uint8_t>(
        std::ranges::count_if(ends, [i](uint32_t end) { return i >= end; }));
  }
  return steps;
}

// Of the mean size of the coefficients beside, times 128.
constexpr std::array<uint8_t, 256> kBesideSteps =
    StepsOf<256>(std::array<uint32_t, 7>{1, 3, 6, 12, 24, 48, 96});
// Of the sum of the five sizes next to a coefficient.
constexpr std::array<uint8_t, 512> kNearSteps =
    StepsOf<512>(std::array<uint32_t, 15>{1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 24,
                                          32, 48, 64, 100});
// Of the sum of a coefficient's column and row.
constexpr std::array<uint8_t, 64> kDiagonalSteps =
    StepsOf<64>(std::array<uint32_t, 4>{1, 2, 5, 9});

// Sizes are taken for this in the sums around, so that kNearSteps has them all.
constexpr uint32_t kMostNear = 60;
// So that a sum of them is in 16 bits.
constexpr uint32_t kMostMean = 4000;

}  // namespace

template <bool kReads>
bool H265FastModel<kReads>::Begin(const H265ParameterSets::Slice &slice) {
  slice_type_ = static_cast<uint32_t>(slice.header.type);
  slice_quantizer_ = slice.header.quantizer;
  temporal_ = slice.header.temporal;
  chroma_ = slice.sequence.planes_chroma();
  std::optional<bool> begins = pictures_.Begin(slice);
  if (!begins.has_value()) return false;
  if (!*begins) return true;
  // With room for a block that reaches out of the picture. What they have of
  // the last one is not looked at, since the picture's cells say so.
  for (uint32_t plane = 0; plane < 3; ++plane) {
    lefts_[plane].resize(size_t{picture().cell_rows()} + 16);
    aboves_[plane].resize(size_t{picture().cell_columns()} + 16);
  }
  return true;
}

template <bool kReads>
bool H265FastModel<kReads>::EndOfSlice(const H265Place &place, bool value) {
  uint32_t next = place.tree + 1;
  return Rare(value, All(kEnd, next == picture().trees(),
                         next % picture().columns() == 0));
}

template <bool kReads>
uint8_t H265FastModel<kReads>::Padding(uint8_t value) {
  return static_cast<uint8_t>(Tree(value, 8, kPadding, 0, {0, 0, 0}));
}

template <bool kReads>
void H265FastModel<kReads>::Samples(std::span<uint8_t> samples) {
  for (uint8_t &sample : samples) {
    sample = static_cast<uint8_t>(coder_.Plain(sample, 8));
  }
}

template <bool kReads>
bool H265FastModel<kReads>::MergesOffsets(const H265Place &place, bool is_above,
                                          bool value) {
  uint32_t luma = pictures_.OffsetsNear(place.tree, 0);
  return Bit(value, kMergesOffsets, is_above ? 1 : 0,
             {All(is_above), All(luma, is_above),
              All(luma, pictures_.OffsetsNear(place.tree, 1), is_above)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::OffsetType(const H265Place &place,
                                           uint32_t plane, uint32_t value) {
  uint32_t luma = plane == 0 ? 5 : picture().OffsetsOf(place.tree)[0];
  return Tree(value, 2, kOffsetType, plane,
              {All(plane), All(pictures_.OffsetsNear(place.tree, plane), plane),
               All(plane, luma)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::Offset(const H265Place &, uint32_t plane,
                                       uint32_t type, uint32_t number,
                                       uint32_t before, uint32_t most,
                                       uint32_t value) {
  return Unary(value, most, kOffset, type,
               {All(plane > 0, type, number), All(before, number, type, 1),
                All(before, plane, number)});
}

template <bool kReads>
bool H265FastModel<kReads>::OffsetSign(const H265Place &, bool value) {
  return coder_.Plain(value ? 1 : 0, 1) != 0;
}

template <bool kReads>
uint32_t H265FastModel<kReads>::OffsetBand(const H265Place &, uint32_t,
                                           uint32_t value) {
  return coder_.Plain(value, 5);
}

template <bool kReads>
uint32_t H265FastModel<kReads>::OffsetEdge(const H265Place &place,
                                           uint32_t plane, uint32_t value) {
  return Tree(
      value, 2, kOffsetPlace, 0,
      {All(plane, 2), All(pictures_.OffsetsNear(place.tree, 3), plane, 3), 0});
}

template <bool kReads>
bool H265FastModel<kReads>::Split(const H265Place &place, uint32_t near,
                                  bool value) {
  uint32_t x = place.x;
  uint32_t y = place.y;
  uint32_t side = 1U << place.size;
  uint32_t depth = place.depth;
  H265Around around = pictures_.AroundOf(x, y, side);
  auto depth_of = [](const H265Cell *cell) {
    return Of(cell, &H265Cell::depth, 5);
  };
  // How many quarters were split further in the picture before.
  uint32_t deeper = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const H265Cell *cell = pictures_.Before(x + i % 2 * side / 2 + side / 4,
                                            y + i / 2 * side / 2 + side / 4);
    if (cell != nullptr && cell->depth > depth) ++deeper;
  }
  int32_t kind = KindOf(pictures_.Before(x + side / 2, y + side / 2));
  return Bit(
      value, kSplit, depth * 4 + near,
      {All(depth, deeper, depth_of(around.left), depth_of(around.above), kind),
       All(depth, KindOf(around.left), KindOf(around.above), near),
       All(depth, depth_of(around.before), deeper)});
}

template <bool kReads>
bool H265FastModel<kReads>::Lossless(const H265Place &place, bool value) {
  return Rare(value, All(kLossless, Of(picture().Find(place.x - 1, place.y),
                                       &H265Cell::is_lossless, 2)));
}

template <bool kReads>
bool H265FastModel<kReads>::Skipped(const H265Place &place, uint32_t near,
                                    bool value) {
  uint32_t x = place.x;
  uint32_t y = place.y;
  uint32_t side = 1U << place.size;
  uint32_t size = place.size;
  H265Around around = pictures_.AroundOf(x, y, side);
  const H265Cell *middle = pictures_.Before(x + side / 2, y + side / 2);
  return Bit(
      value, kSkipped, near * 4 + size - 3,
      {All(KindOf(around.left), KindOf(around.above),
           KindOf(picture().Find(x - 1, y + side - 1)), KindOf(around.right),
           size, KindOf(middle)),
       All(CountOf(around.left), CountOf(around.above), near),
       All(Of(middle, &H265Cell::coding, 0), size, near, KindOf(middle))});
}

template <bool kReads>
bool H265FastModel<kReads>::Intra(const H265Place &place, bool value) {
  uint32_t size = place.size;
  H265Around around = pictures_.AroundOf(place.x, place.y, 1U << size);
  int32_t left = KindOf(around.left);
  int32_t above = KindOf(around.above);
  return Bit(value, kIntra, size - 3,
             {All(left, above, size), All(KindOf(around.right), left, above, 1),
              All(KindOf(around.before), size)});
}

template <bool kReads>
H265Shape H265FastModel<kReads>::Shape(const H265Place &place, bool, bool,
                                       H265Shape value) {
  uint32_t size = place.size;
  H265Around around = pictures_.AroundOf(place.x, place.y, 1U << size);
  auto shape_of = [](const H265Cell *cell) {
    return Of(cell, &H265Cell::shape, 9);
  };
  uint32_t before = All(shape_of(around.before), KindOf(around.before), size);
  if (place.is_intra) {
    bool is_quartered =
        Bit(value != H265Shape::kWhole, kShape, 8 + size - 3,
            {All(size, 1),
             All(shape_of(around.left), shape_of(around.above), size), before});
    return is_quartered ? H265Shape::kQuarters : H265Shape::kWhole;
  }
  return static_cast<H265Shape>(
      Tree(static_cast<uint32_t>(value), 3, kShape, size - 3,
           {All(size, 0),
            All(CandidateOf(around.left), CandidateOf(around.above), size),
            before}));
}

template <bool kReads>
bool H265FastModel<kReads>::HasSamples(const H265Place &, bool value) {
  return Rare(value, All(kLossless, 9));
}

template <bool kReads>
bool H265FastModel<kReads>::IsForeseen(const H265Place &place, uint32_t number,
                                       bool value) {
  bool is_quartered = place.shape == H265Shape::kQuarters;
  uint32_t size = place.size;
  uint32_t half = is_quartered ? (1U << size) / 2 : 0;
  uint32_t x = place.x + number % 2 * half;
  uint32_t y = place.y + number / 2 * half;
  int32_t left = ModeOf(picture().Find(x - 1, y));
  int32_t above = ModeOf(picture().Find(x, y - 1));
  return Bit(
      value, kIsForeseen, size - 3 + (is_quartered ? 4 : 0),
      {All(size, is_quartered), All(left, above),
       All(left == above, left < 2, above < 2, size, left == 40, above == 40)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::ForeseenMode(const H265Place &place,
                                             const Modes &foreseen,
                                             uint32_t value) {
  return Unary(value, 2, kForeseenMode, 0,
               {All(foreseen[2], foreseen[1] < 2),
                All(foreseen[0], foreseen[1], place.size), All(foreseen[0])});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::OtherMode(const H265Place &place,
                                          uint32_t number, const Modes &,
                                          uint32_t value) {
  uint32_t half =
      place.shape == H265Shape::kQuarters ? (1U << place.size) / 2 : 0;
  uint32_t x = place.x + number % 2 * half;
  uint32_t y = place.y + number / 2 * half;
  int32_t left = ModeOf(picture().Find(x - 1, y));
  int32_t above = ModeOf(picture().Find(x, y - 1));
  return Tree(value, 5, kOtherMode, number,
              {All(above, 2), All(left, 1), All(left, above)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::ChromaMode(const H265Place &place,
                                           uint32_t luma, uint32_t value) {
  uint32_t size = place.size;
  // 4, that of luma, is the likeliest.
  return 4 - Unary(4 - value, 4, kChromaMode, size - 3,
                   {All(size, place.shape), All(luma, size, place.shape),
                    All(luma)});
}

template <bool kReads>
bool H265FastModel<kReads>::Merges(const H265Place &place, const H265Part &part,
                                   bool value) {
  H265Around around = pictures_.AroundOf(part.x, part.y, part.width);
  uint32_t size = place.size;
  bool left = IsMerged(around.left);
  bool above = IsMerged(around.above);
  // Whether the first part of the block does.
  uint32_t first = part.number == 0                            ? 2
                   : IsMerged(&picture().At(place.x, place.y)) ? 1
                                                               : 0;
  return Bit(value, kMerges, first * 4 + size - 3,
             {All(left, above, part.width * 128 + part.height),
              All(KindOf(around.left), KindOf(around.above), size, first),
              All(left, above, IsMerged(around.before), first)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::Candidate(const H265Place &place,
                                          const H265Part &part, uint32_t most,
                                          uint32_t value) {
  H265Around around = pictures_.AroundOf(part.x, part.y, part.width);
  bool is_skipped = picture().At(part.x, part.y).kind == H265Kind::kSkipped;
  return Unary(value, most, kCandidate, (is_skipped ? 4 : 0) + place.size - 3,
               {All(CandidateOf(around.right), CandidateOf(around.left),
                    CandidateOf(around.above)),
                All(KindOf(around.left), KindOf(around.above), is_skipped, 5),
                All(CandidateOf(around.before), is_skipped)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::Lists(const H265Place &place,
                                      const H265Part &part, bool may_be_both,
                                      uint32_t value) {
  H265Around around = pictures_.AroundOf(part.x, part.y, part.width);
  int32_t left = ListsOf(around.left);
  int32_t above = ListsOf(around.above);
  return Tree(value, 2, kLists, place.depth + (may_be_both ? 4 : 0),
              {All(left, above, may_be_both), All(part.width, part.height),
               All(left, above, ListsOf(around.before))});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::Reference(const H265Place &place,
                                          const H265Part &part, uint32_t most,
                                          uint32_t value) {
  H265Around around = pictures_.AroundOf(part.x, part.y, part.width);
  uint32_t list = part.list;
  int32_t left = ReferenceOf(around.left, list);
  int32_t above = ReferenceOf(around.above, list);
  return Unary(
      value, most, kReference, list * 4 + place.size - 3,
      {All(list == 0 ? 20 : part.references[0], left, above), All(list, most),
       All(left, above, ReferenceOf(around.right, list), list)});
}

template <bool kReads>
bool H265FastModel<kReads>::Predictor(const H265Place &place,
                                      const H265Part &part, bool value) {
  uint32_t list = part.list;
  return Bit(value, kPredictor, list,
             {All(Rough(part.motion[list][0]), Rough(part.motion[list][1])),
              All(place.size, place.shape, part.number),
              All(ListsOf(picture().Find(part.x - 1, part.y)),
                  ListsOf(picture().Find(part.x, part.y - 1)))});
}

template <bool kReads>
std::array<int32_t, 2> H265FastModel<kReads>::Motion(
    const H265Place &place, const H265Part &part,
    std::array<int32_t, 2> value) {
  H265Around around = pictures_.AroundOf(part.x, part.y, part.width);
  const H265Cell *first =
      part.number == 0 ? nullptr : &picture().At(place.x, place.y);
  uint32_t list = part.list;
  int32_t reference = part.references[list];
  bool has_both = part.references[0] >= 0 && part.references[1] >= 0;
  std::array<int32_t, 2> result = {};
  for (uint32_t i = 0; i < 2; ++i) {
    int32_t left = MotionOf(around.left, list, i);
    int32_t above = MotionOf(around.above, list, i);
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
              {i == 0 ? All(reference, has_both, temporal_, step)
                      : All(Rough(MotionOf(first, list, i)), part.number, step),
               All(MotionKind(around.left, list),
                   MotionKind(around.above, list), step, place.size),
               i == 0 ? All(near) : All(reference, near, list)});
    if (bits == 0) continue;
    uint32_t read = 1;
    uint32_t rest = bits - 1;
    if (rest > 0) {
      --rest;
      bool bit = Rare((size >> rest & 1) != 0, All(kMotionSize, i, bits));
      read = bit ? 3 : 2;
    }
    if (rest > 0) {
      uint32_t lower = size & ((1U << rest) - 1);
      read = read << rest | coder_.Plain(lower, rest);
    }
    bool is_negative =
        Bit(value[i] < 0, kMotionSign + i, 0,
            {All(RoughWithSign(of_other), list), All(RoughWithSign(across), i),
             All(RoughWithSign(left), RoughWithSign(above))});
    result[i] = static_cast<int32_t>(read);
    if (is_negative) result[i] = -result[i];
  }
  return result;
}

template <bool kReads>
bool H265FastModel<kReads>::HasResidual(const H265Place &place, bool value) {
  uint32_t size = place.size;
  H265Around around = pictures_.AroundOf(place.x, place.y, 1U << size);
  return Bit(value, kHasResidual, size - 3,
             {All(CountOf(around.left), CountOf(around.above), size),
              All(temporal_, size),
              All(KindOf(around.left), KindOf(around.above), size)});
}

template <bool kReads>
bool H265FastModel<kReads>::SplitTransform(const H265Place &place,
                                           const H265Transform &transform,
                                           bool value) {
  uint32_t size = transform.size;
  bool is_intra = place.is_intra;
  H265Around around = pictures_.AroundOf(transform.x, transform.y, 1U << size);
  const H265Cell &cell = picture().At(transform.x, transform.y);
  return Bit(value, kSplitTransform, size - 2 + (is_intra ? 4 : 0),
             {All(place.shape, place.size, size),
              All(Of(around.left, &H265Cell::transform, 0),
                  Of(around.above, &H265Cell::transform, 0), size, is_intra,
                  transform.depth),
              All(is_intra ? cell.mode : 40 + cell.candidate, size)});
}

template <bool kReads>
bool H265FastModel<kReads>::HasChroma(const H265Place &place,
                                      const H265Transform &transform,
                                      uint32_t plane, uint32_t half,
                                      std::array<uint32_t, 2> others,
                                      bool value) {
  uint32_t size = transform.size;
  H265Around around = pictures_.AroundOf(transform.x, transform.y, 1U << size);
  // What the first chroma plane has here.
  uint32_t first = plane == 2 ? others[0] : 4;
  return Bit(value, kHasChroma,
             transform.depth % 4 + (plane == 2 ? 4 : 0) +
                 (plane == 2 && first != 0 ? 8 : 0),
             {All(Has(around.left, plane), Has(around.above, plane), size,
                  place.is_intra, plane, first),
              All(place.quantizer, size, plane),
              All(CountOf(around.left), CountOf(around.above), plane, first,
                  half, others[1])});
}

template <bool kReads>
bool H265FastModel<kReads>::HasLuma(const H265Place &place,
                                    const H265Transform &transform,
                                    uint32_t chroma, bool value) {
  uint32_t x = transform.x;
  uint32_t y = transform.y;
  uint32_t size = transform.size;
  bool is_intra = place.is_intra;
  H265Around around = pictures_.AroundOf(x, y, 1U << size);
  return Bit(
      value, kHasLuma,
      (transform.depth > 0 ? 1 : 0) + (is_intra ? 2 : 0) +
          (chroma != 0 ? 4 : 0),
      {All(Has(around.left, 0), Has(around.above, 0), Has(around.right, 0),
           Has(picture().Find(x - 1, y - 1), 0), size, chroma),
       All(CountOf(around.left), CountOf(around.above), size, transform.depth,
           is_intra),
       All(place.quantizer, size, is_intra)});
}

template <bool kReads>
int32_t H265FastModel<kReads>::QuantizerChange(const H265Place &place,
                                               int32_t value) {
  constexpr int32_t kNone = 99;
  H265Around around = pictures_.AroundOf(place.x, place.y, 1U << place.size);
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
      {All(before, so_far), All(left, above), All(left + above, last_change_)});
  auto half = static_cast<int32_t>((number + 1) / 2);
  last_change_ = number % 2 == 1 ? half : -half;
  return last_change_;
}

template <bool kReads>
bool H265FastModel<kReads>::ChangesChromaQuantizer(const H265Place &,
                                                   bool value) {
  return Rare(value, All(kChromaQuantizer));
}

template <bool kReads>
uint32_t H265FastModel<kReads>::ChromaQuantizer(const H265Place &,
                                                uint32_t most, uint32_t value) {
  uint32_t i = 0;
  while (i < most && Rare(value > i, All(kChromaQuantizer, 1, i))) ++i;
  return i;
}

template <bool kReads>
const typename H265FastModel<kReads>::Kept &H265FastModel<kReads>::KeptAt(
    const H265Block &block, bool is_left) const {
  static constexpr Kept kNone;
  const H265Cell *cell = is_left ? picture().Find(block.x - 1, block.y)
                                 : picture().Find(block.x, block.y - 1);
  if (cell == nullptr || Has(cell, block.plane) == 0) return kNone;
  return is_left ? lefts_[block.plane][block.y / 4]
                 : aboves_[block.plane][block.x / 4];
}

template <bool kReads>
void H265FastModel<kReads>::SetBeside() {
  beside_ = {};
  if (left_->sum + above_->sum == 0) return;
  // Each with those around it, which count half as much, and a quarter at the
  // corners. Beyond the edges they are 0.
  std::array<std::array<uint32_t, 6>, 6> means = {};
  for (uint32_t i = 0; i < 16; ++i) {
    means[i / 4 + 1][i % 4 + 1] = uint32_t{left_->means[i]} + above_->means[i];
  }
  for (uint32_t i = 0; i < 16; ++i) {
    auto row = [&, column = i % 4](uint32_t y) {
      return means[y][column] + 2 * means[y][column + 1] + means[y][column + 2];
    };
    uint32_t sum = row(i / 4) + 2 * row(i / 4 + 1) + row(i / 4 + 2);
    beside_[i] = kBesideSteps[std::min<size_t>(sum / 4, 255)];
  }
}

template <bool kReads>
void H265FastModel<kReads>::BeginBlock(const H265Place &place,
                                       H265Block &block) {
  uint32_t size = block.size;
  bool is_chroma = block.plane != 0;
  kind_ = size - 2 + (is_chroma ? 4 : 0);
  type_ = (kind_ * 4 + (block.is_intra ? 1 + block.scan : 0)) * 2;
  quantizer_ = static_cast<uint32_t>(place.quantizer + 64) / 2;
  const H265Cell &cell = picture().At(block.x, block.y);
  mode_ = block.is_intra ? block.mode
                         : 40 + static_cast<uint32_t>(cell.shape) * 2 +
                               (IsMerged(&cell) ? 1 : 0);
  left_ = &KeptAt(block, /*is_left=*/true);
  above_ = &KeptAt(block, /*is_left=*/false);
  density_ = static_cast<uint32_t>(Rough(
      static_cast<int32_t>((left_->sum + above_->sum) * 16 >> (size + 2))));
  if (block.may_skip_transform) {
    block.skips_transform =
        Rare(block.skips_transform,
             All(kSkipsTransform, is_chroma, place.is_intra, density_));
  }
  if (block.skips_transform) ++type_;
  SetBeside();
  kept_ = {.size = static_cast<uint8_t>(size)};
  std::fill_n(levels_.begin(), kWide * ((1U << size) + kBeyond), 0);
}

template <bool kReads>
H265Spot H265FastModel<kReads>::Last(const H265Block &block, H265Spot value) {
  // That of another block in the measure of this one, in rough steps.
  auto last_of = [&](const Kept &kept, bool is_row) {
    if (kept.sum == 0) return kNoStep;
    uint32_t last = is_row ? kept.row : kept.column;
    return Step(kept.size > block.size ? last >> (kept.size - block.size)
                                       : last << (block.size - kept.size));
  };
  std::array<uint32_t, 2> places = {value.column, value.row};
  // The prefix of the column.
  uint32_t first = 15;
  for (uint32_t i = 0; i < 2; ++i) {
    bool is_row = i == 1;
    uint32_t prefix = Tree(
        H265PlacePrefix(places[i]), 4, kLast + i,
        (block.plane != 0 ? 8 : 0) + std::min(density_, 7U),
        {is_row ? All(type_, first) : All(type_, density_),
         All(type_, last_of(*left_, is_row), last_of(*above_, is_row), first),
         is_row ? All(type_, mode_) : All(type_, quantizer_)});
    first = prefix;
    uint32_t place = prefix;
    if (prefix >= 4) {
      uint32_t bits = prefix / 2 - 2;
      bool bit =
          Rare((places[i] >> bits & 1) != 0, All(kLast, prefix, i, kind_));
      place = (2 + prefix % 2) * 2 + (bit ? 1 : 0);
      if (bits > 0) {
        uint32_t lower = places[i] & ((1U << bits) - 1);
        place = place << bits | coder_.Plain(lower, bits);
      }
    }
    places[i] = std::min(place, (1U << block.size) - 1);
  }
  kept_.column = static_cast<uint8_t>(places[0]);
  kept_.row = static_cast<uint8_t>(places[1]);
  return SpotOfH265Block(block, places[0], places[1]);
}

template <bool kReads>
bool H265FastModel<kReads>::HasSquare(const H265Block &block,
                                      const H265SquarePlace &at, bool value) {
  // A quarter of the block is this many squares wide, or less than one.
  uint32_t size = block.size - 2;
  uint32_t beside = beside_[(at.row * 4 >> size) * 4 + (at.column * 4 >> size)];
  auto near = static_cast<uint32_t>(std::popcount(at.near));
  return Bit(value, kHasSquare,
             near + (block.plane != 0 ? 4 : 0) + (size == 3 ? 8 : 0),
             {All(type_, at.row * 8 + at.column, near),
              All(type_, beside, at.near), All(type_, density_, at.number)});
}

template <bool kReads>
uint32_t H265FastModel<kReads>::Size(std::array<SingleCell, 16> &cells,
                                     uint32_t value) {
  // Sizes up to 4 have a class each. Then there are two for each number of
  // bits, by the second highest one, and the lower bits are plain.
  constexpr uint32_t kPlainBegins = 4;
  constexpr uint32_t kUnary = 15;
  // The one with INT16_MAX + 1, the largest that a coefficient may be.
  constexpr uint32_t kMostClass = 29;
  uint32_t less = value - 1;
  uint32_t wanted = less;
  if (less >= kPlainBegins) {
    auto bits = static_cast<uint32_t>(std::bit_width(less)) - 1;
    wanted = 2 * bits + (less >> (bits - 1) & 1);
  }
  uint32_t found = 0;
  while (found < kUnary && coder_.Bit(wanted > found, cells[found])) ++found;
  if (found == kUnary) {
    while (found < kMostClass && coder_.Plain(wanted > found ? 1 : 0, 1) != 0) {
      ++found;
    }
  }
  if (found < kPlainBegins) return found + 1;
  uint32_t bits = found / 2 - 1;
  uint32_t lower = less & ((1U << bits) - 1);
  return ((2 | (found & 1)) << bits) + coder_.Plain(lower, bits) + 1;
}

template <bool kReads>
void H265FastModel<kReads>::Coefficients(const H265Block &block,
                                         const H265SquarePlace &at,
                                         H265Square &square) {
  uint32_t is_chroma = block.plane != 0 ? 1 : 0;
  uint32_t shift = block.size - 2;
  H265SignificantContextsOf contexts(block, at);
  const H265Scan &spots = kH265Scans[block.scan][2];
  // By spot. One that reads has none.
  std::array<uint16_t, 16> wanted = {};
  if constexpr (!kReads) {
    for (uint32_t i = 0; i < square.count; ++i) {
      wanted[square.spots[i]] = square.sizes[i];
    }
  }
  uint32_t signs = square.signs;
  square.count = 0;
  bool must = at.has_first;
  for (uint32_t spot = at.first + 1; spot-- > 0; must = false) {
    uint32_t x = at.column * 4 + spots.columns[spot];
    uint32_t y = at.row * 4 + spots.rows[spot];
    size_t place = y * kWide + x;
    auto level = [&](uint32_t right, uint32_t below) {
      return uint32_t{levels_[place + below * kWide + right]};
    };
    uint32_t next = level(1, 0) + level(0, 1);
    uint32_t further = level(2, 0) + level(0, 2) + level(1, 1);
    uint32_t furthest = level(3, 0) + level(0, 3) + level(2, 1) + level(1, 2);
    uint32_t beside = beside_[(y >> shift) * 4 + (x >> shift)];
    // The only one left of which it is known that there is one.
    if (spot == 0 && at.has_any && square.count == 0) must = true;
    if (!must) {
      uint32_t around = std::min<uint32_t>(
          2 * next + further + (furthest + 1) / 2, kNears - 1);
      SingleCell &cell =
          not_zero_[(contexts[spot] * kNears + around) * kBesides + beside];
      if (!coder_.Bit(wanted[spot] != 0, cell)) continue;
    }
    size_t context = is_chroma * kDiagonals + kDiagonalSteps[x + y];
    context = context * kBesides + beside;
    context = context * kNears + kNearSteps[next + further];
    uint32_t size = Size(sizes_[context], wanted[spot]);
    levels_[place] = static_cast<uint8_t>(std::min(size, kMostNear));
    square.Add(spot, size);
  }
  if (square.count == 0) return;
  // The last sign may follow from the sizes.
  uint32_t sum = square.SumOfSizes();
  bool hides = square.HidesSign(block);
  uint32_t coded = square.count - (hides ? 1 : 0);
  if (coded > 0)
    signs = coder_.Plain(signs >> (16 - coded), coded) << (16 - coded);
  if (hides) signs |= (sum & 1) << (16 - square.count);
  square.signs = signs;
  kept_.sum += sum;
  // A sixteenth of the block is a square or more, or a few coefficients.
  if (shift >= 2) {
    kept_.means[(at.row >> (shift - 2)) * 4 + (at.column >> (shift - 2))] +=
        static_cast<uint16_t>(std::min(sum, kMostMean));
    return;
  }
  for (uint32_t i = 0; i < square.count; ++i) {
    uint32_t x = at.column * 4 + spots.columns[square.spots[i]];
    uint32_t y = at.row * 4 + spots.rows[square.spots[i]];
    kept_.means[(y >> shift) * 4 + (x >> shift)] +=
        static_cast<uint16_t>(std::min<uint32_t>(square.sizes[i], kMostMean));
  }
}

template <bool kReads>
void H265FastModel<kReads>::EndBlock(const H265Block &block) {
  uint32_t shift = 2 * (block.size - 2);
  for (uint16_t &mean : kept_.means) {
    mean = static_cast<uint16_t>(
        std::min(uint32_t{mean} * 16 >> shift, kMostMean));
  }
  // In cells, which are of luma.
  bool is_narrow = block.plane != 0 && chroma_ != 3;
  bool is_low = block.plane != 0 && chroma_ == 1;
  uint32_t width = 1U << (block.size - 2 + (is_narrow ? 1 : 0));
  uint32_t height = 1U << (block.size - 2 + (is_low ? 1 : 0));
  std::fill_n(&lefts_[block.plane][block.y / 4], height, kept_);
  std::fill_n(&aboves_[block.plane][block.x / 4], width, kept_);
}

template class H265FastModel<false>;
template class H265FastModel<true>;

}  // namespace refold
