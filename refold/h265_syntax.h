// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The syntax elements of a coding tree, as CABAC codes them (ITU-T H.265, 9.3.3
// and 9.3.4).
//
// Each is written down once for both directions: a function gets the value to
// write, which one that reads ignores, and returns the value that was read or
// written. For a value that no stream has, a writer writes another.
#ifndef REFOLD_H265_SYNTAX_H_
#define REFOLD_H265_SYNTAX_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <utility>
#include <vector>

#include "refold/h264_cabac.h"
#include "refold/h264_syntax.h"
#include "refold/h265_contexts.h"
#include "refold/h265_headers.h"

namespace refold {

// How a coding block is divided for prediction (PartMode, table 7-10): not at
// all, into halves above each other or beside each other, into quarters, and
// into a quarter of it and the rest, which is the quarter that the name says.
enum class H265Shape : uint8_t {
  kWhole,
  kRows,
  kColumns,
  kQuarters,
  kTop,
  kBottom,
  kLeft,
  kRight,
};

// A block of the tree that a coding block is split into for its transforms.
struct H265Transform {
  // Of its samples of luma.
  uint32_t x = 0;
  uint32_t y = 0;
  // The logarithm of how wide it is, and how often it was split since the
  // coding block.
  uint32_t size = 0;
  uint32_t depth = 0;
};

// A square block of coefficients.
struct H265Block {
  // Of the samples of luma in the same place.
  uint32_t x = 0;
  uint32_t y = 0;
  // The logarithm of how wide it is, in samples of its plane.
  uint32_t size = 2;
  // 0 for luma, 1 and 2 for chroma.
  uint32_t plane = 0;
  // Which of the blocks that are coded together: for luma of a quarter which
  // quarter, and for chroma which half.
  uint32_t number = 0;
  // The mode, if it is of intra.
  bool is_intra = false;
  uint32_t mode = 0;
  // scanIdx: 0 for diagonals, 1 for rows, 2 for columns.
  uint32_t scan = 0;
  // The sign of one coefficient may follow from the others.
  bool hides_signs = false;
  bool may_skip_transform = false;
  // An element, which stands before the coefficients.
  bool skips_transform = false;
};

// In which order the squares of 4x4 of a block are coded, and the coefficients
// of a square: from the last to the first (6.5.3 to 6.5.5).
struct H265Scan {
  std::array<uint8_t, 64> columns = {};
  std::array<uint8_t, 64> rows = {};
};

constexpr H265Scan MakeH265Scan(uint32_t kind, uint32_t side) {
  H265Scan scan;
  size_t at = 0;
  auto add = [&](uint32_t column, uint32_t row) {
    scan.columns[at] = static_cast<uint8_t>(column);
    scan.rows[at] = static_cast<uint8_t>(row);
    ++at;
  };
  for (uint32_t i = 0; i < (kind == 0 ? 2 * side - 1 : side); ++i) {
    for (uint32_t j = 0; j < side; ++j) {
      if (kind == 1) add(j, i);
      if (kind == 2) add(i, j);
      // From the lower left to the upper right.
      if (kind == 0 && j <= i && i - j < side) add(j, i - j);
    }
  }
  return scan;
}

// By scanIdx and the logarithm of how many there are in a row.
inline constexpr std::array<std::array<H265Scan, 4>, 3> kH265Scans = [] {
  std::array<std::array<H265Scan, 4>, 3> scans;
  for (uint32_t kind = 0; kind < 3; ++kind) {
    for (uint32_t size = 0; size < 4; ++size) {
      scans[kind][size] = MakeH265Scan(kind, 1U << size);
    }
  }
  return scans;
}();

// Where a coefficient stands in the coding order of its block.
struct H265Spot {
  uint32_t column = 0;
  uint32_t row = 0;
  uint32_t number = 0;
};

// The last one that is not 0. Some one of `values` must be.
inline H265Spot LastOfH265Block(const H265Block &block,
                                std::span<const int32_t> values) {
  const H265Scan &squares = kH265Scans[block.scan][block.size - 2];
  const H265Scan &spots = kH265Scans[block.scan][2];
  for (uint32_t i = 1U << (2 * block.size - 4); i-- > 0;) {
    for (uint32_t j = 16; j-- > 0;) {
      uint32_t column = squares.columns[i] * 4U + spots.columns[j];
      uint32_t row = squares.rows[i] * 4U + spots.rows[j];
      if (values[(row << block.size) + column] != 0) {
        return {.column = column, .row = row, .number = i * 16 + j};
      }
    }
  }
  return {};
}

// The one at a place in the block.
inline H265Spot SpotOfH265Block(const H265Block &block, uint32_t column,
                                uint32_t row) {
  const H265Scan &squares = kH265Scans[block.scan][block.size - 2];
  const H265Scan &spots = kH265Scans[block.scan][2];
  uint32_t square = 0;
  while (squares.columns[square] != column / 4 ||
         squares.rows[square] != row / 4) {
    ++square;
  }
  uint32_t spot = 0;
  while (spots.columns[spot] != column % 4 || spots.rows[spot] != row % 4) {
    ++spot;
  }
  return {.column = column, .row = row, .number = square * 16 + spot};
}

// The prefix of a place (9.3.4.2.3 and 7.4.9.11): the place itself if it is
// less than 4, and otherwise its two highest bits and how many follow.
inline uint32_t H265PlacePrefix(uint32_t place) {
  if (place < 4) return place;
  auto bits = static_cast<uint32_t>(std::bit_width(place)) - 1;
  return 2 * bits + (place >> (bits - 1) & 1);
}

// Where the contexts of a walk come from when it begins a part of its slice
// (9.3.1).
enum class H265Start : uint8_t {
  kAnew,
  // As they were after the second tree of the row above.
  kAbove,
  // As they were at the end of the slice segment before.
  kBefore,
};

// Contexts that are kept for later.
struct H265KeptContexts {
  H265Contexts above = {};
  H265Contexts before = {};
};

// The coefficients that a stream may have. (Those of the extension for more
// precision are larger, and the walk does not know it.)
inline constexpr int32_t kH265MostCoefficient = INT16_MAX;

// The most bytes that a slice may have. A damaged record could say many more.
inline constexpr size_t kMostH265Slice = size_t{4} << 20;

// `Bits` is H264BitsIn or H264BitsOut.
template <class Bits>
class H265Syntax {
 public:
  // `bits` and `kept` must outlive this. `kept` stays for the segments that
  // depend on this one.
  H265Syntax(Bits &bits, H265KeptContexts &kept, const H265SliceHeader &header)
      : bits_(bits),
        kept_(kept),
        table_(header.context_table),
        quantizer_(header.quantizer),
        contexts_(StartH265Contexts(table_, quantizer_)) {}

  // False once the data ended too early or became too long, or a number was
  // none that a stream may have.
  bool ok() const {
    if constexpr (Bits::kReads) return ok_ && bits_.ok();
    return ok_ && bits_.position() <= 8 * kMostH265Slice;
  }

  // `Place` is H265Place (refold/h265_slice.h). CABAC has no use for it.
  // `near` in each of these is ctxInc, which follows from the blocks to the
  // left and above.

  void Start(H265Start start);
  // The second tree of a row, or the slice segment, has ended.
  void KeepForBelow() { kept_.above = contexts_; }
  void KeepForNext() { kept_.before = contexts_; }
  template <class Place>
  bool EndOfSlice(const Place &, bool value) {
    return bits_.Terminate(value);
  }
  // The end of a tile, or of a row that others need not wait for. Its padding
  // comes next, and then Restart().
  void EndOfPart() {
    if (!bits_.Terminate(true)) ok_ = false;
  }
  void Restart() {
    parts_.push_back((bits_.position() + 7) / 8);
    bits_.Bytes({});
  }
  // Where each part but the first began, in bytes of what is read or written.
  const std::vector<size_t> &parts() const { return parts_; }
  // The bits that fill the last byte after the end of a part.
  uint8_t Padding(uint8_t value) { return bits_.Padding(value); }

  template <class Place>
  bool MergesOffsets(const Place &, bool, bool value) {
    return Decision(kH265MergeOffsets, value);
  }
  // Of luma or a chroma plane: 0 for none, 1 for bands and 2 for edges.
  template <class Place>
  uint32_t OffsetType(const Place &, uint32_t, uint32_t value) {
    if (!Decision(kH265OffsetType, value != 0)) return 0;
    return bits_.Bypass(value == 2) ? 2 : 1;
  }
  // The first, second, third or fourth, and the one before it.
  template <class Place>
  uint32_t Offset(const Place &, uint32_t, uint32_t, uint32_t, uint32_t,
                  uint32_t most, uint32_t value) {
    return PlainUnary(0, most, value);
  }
  template <class Place>
  bool OffsetSign(const Place &, bool value) {
    return bits_.Bypass(value);
  }
  template <class Place>
  uint32_t OffsetBand(const Place &, uint32_t, uint32_t value) {
    return PlainBits(5, value);
  }
  template <class Place>
  uint32_t OffsetEdge(const Place &, uint32_t, uint32_t value) {
    return PlainBits(2, value);
  }

  template <class Place>
  bool Split(const Place &, uint32_t near, bool value) {
    return Decision(kH265Split + near, value);
  }
  template <class Place>
  bool Lossless(const Place &, bool value) {
    return Decision(kH265Lossless, value);
  }
  template <class Place>
  bool Skipped(const Place &, uint32_t near, bool value) {
    return Decision(kH265Skipped + near, value);
  }
  template <class Place>
  bool Intra(const Place &, bool value) {
    return Decision(kH265Intra, value);
  }
  // `is_smallest` if the block cannot be split.
  template <class Place>
  H265Shape Shape(const Place &place, bool is_smallest, bool may_be_unequal,
                  H265Shape value);
  template <class Place>
  bool HasSamples(const Place &, bool value) {
    return bits_.Terminate(value);
  }
  // Those of a block that has them, after padding.
  void Samples(std::span<uint8_t> samples) { bits_.Bytes(samples); }

  // `foreseen` are the three modes that are likely.
  using Modes = std::array<uint32_t, 3>;
  template <class Place>
  bool IsForeseen(const Place &, uint32_t, bool value) {
    return Decision(kH265Foreseen, value);
  }
  template <class Place>
  uint32_t ForeseenMode(const Place &, const Modes &, uint32_t value) {
    return PlainUnary(0, 2, value);
  }
  template <class Place>
  uint32_t OtherMode(const Place &, uint32_t, const Modes &, uint32_t value) {
    return PlainBits(5, value);
  }
  // 4 for that of luma, which is given.
  template <class Place>
  uint32_t ChromaMode(const Place &, uint32_t, uint32_t value) {
    if (!Decision(kH265ChromaMode, value != 4)) return 4;
    return PlainBits(2, value);
  }

  // `Part` is H265Part (refold/h265_slice.h).
  template <class Place, class Part>
  bool Merges(const Place &, const Part &, bool value) {
    return Decision(kH265Merges, value);
  }
  template <class Place, class Part>
  uint32_t Candidate(const Place &, const Part &, uint32_t most,
                     uint32_t value) {
    if (!Decision(kH265Candidate, value > 0)) return 0;
    return PlainUnary(1, most, value);
  }
  // 0 and 1 for one of the lists, and 2 for both.
  template <class Place, class Part>
  uint32_t Lists(const Place &place, const Part &, bool may_be_both,
                 uint32_t value) {
    if (may_be_both && Decision(kH265Lists + place.depth, value == 2)) return 2;
    return Decision(kH265Lists + 4, value == 1) ? 1 : 0;
  }
  template <class Place, class Part>
  uint32_t Reference(const Place &, const Part &, uint32_t most,
                     uint32_t value) {
    uint32_t i = 0;
    while (i < std::min(most, 2U) && Decision(kH265Reference + i, value > i)) {
      ++i;
    }
    return i < 2 ? i : PlainUnary(2, most, value);
  }
  // Of one list, less what was predicted, x and y.
  template <class Place, class Part>
  std::array<int32_t, 2> Motion(const Place &place, const Part &,
                                std::array<int32_t, 2> value);
  template <class Place, class Part>
  bool Predictor(const Place &, const Part &, bool value) {
    return Decision(kH265Predictor, value);
  }

  template <class Place>
  bool HasResidual(const Place &, bool value) {
    return Decision(kH265Residual, value);
  }
  template <class Place>
  bool SplitTransform(const Place &, const H265Transform &transform,
                      bool value) {
    return Decision(kH265SplitTransform + 5 - transform.size, value);
  }
  // Of a chroma plane, 1 or 2; in 4:2:2 of each half. `others` are those that
  // are known: of the first plane, and of the first half.
  template <class Place>
  bool HasChroma(const Place &, const H265Transform &transform, uint32_t,
                 uint32_t, std::array<uint32_t, 2>, bool value) {
    return Decision(kH265HasChroma + transform.depth, value);
  }
  // `chroma` has a bit for each chroma plane that has any.
  template <class Place>
  bool HasLuma(const Place &, const H265Transform &transform, uint32_t,
               bool value) {
    return Decision(kH265HasLuma + (transform.depth == 0 ? 1 : 0), value);
  }
  template <class Place>
  int32_t QuantizerChange(const Place &place, int32_t value);
  template <class Place>
  bool ChangesChromaQuantizer(const Place &, bool value) {
    return Decision(kH265ChromaQuantizer, value);
  }
  template <class Place>
  uint32_t ChromaQuantizer(const Place &, uint32_t most, uint32_t value) {
    uint32_t i = 0;
    while (i < most && Decision(kH265ChromaQuantizerNumber, value > i)) ++i;
    return i;
  }

  // The coefficients of a block, row by row, some of which are not 0. One that
  // reads gets them as 0.
  template <class Place>
  void Coefficients(const Place &place, H265Block &block,
                    std::span<int32_t> values);

 private:
  // The coefficients of a square that are not 0, in the order of coding.
  struct Square {
    std::array<int32_t *, 16> at = {};
    std::array<uint8_t, 16> numbers = {};
    uint32_t count = 0;
  };

  bool Decision(uint32_t context, bool bit) {
    return bits_.Decision(contexts_[context], bit);
  }
  uint32_t PlainBits(uint32_t count, uint32_t value) {
    uint32_t result = 0;
    while (count-- > 0) {
      bool bit = bits_.Bypass((value >> count & 1) != 0);
      result = result << 1 | (bit ? 1U : 0U);
    }
    return result;
  }
  // It is at least `least`.
  uint32_t PlainUnary(uint32_t least, uint32_t most, uint32_t value) {
    while (least < most && bits_.Bypass(value > least)) ++least;
    return least;
  }
  // The codes of 9.3.3.3 (k-th order Exp-Golomb).
  uint32_t PlainNumber(uint32_t order, uint32_t value);
  // coeff_abs_level_remaining (9.3.3.11)
  uint32_t Rest(uint32_t rice, uint32_t value);
  uint32_t LastPrefix(uint32_t first, const H265Block &block, uint32_t value);
  uint32_t LastSuffix(uint32_t prefix, uint32_t value);
  H265Spot Last(const H265Block &block, H265Spot value);
  // Which context says whether a coefficient is 0 (9.3.4.2.5). `near` is
  // whether the squares to the right and below have any.
  static uint32_t SignificantContext(const H265Block &block, uint32_t column,
                                     uint32_t row, uint32_t near);
  // Those of `square`, of which one that reads knows only the places.
  // `over_one` is what the last square left (greater1Ctx, 9.3.4.2.6): 0 if it
  // had one over 1.
  void Levels(const H265Block &block, Square &square, uint32_t set,
              uint32_t &over_one);

  Bits &bits_;
  H265KeptContexts &kept_;
  uint32_t table_;
  int32_t quantizer_;
  H265Contexts contexts_;
  std::vector<size_t> parts_;
  bool ok_ = true;
};

template <class Bits>
H265Syntax(Bits &, H265KeptContexts &,
           const H265SliceHeader &) -> H265Syntax<Bits>;

template <class Bits>
void H265Syntax<Bits>::Start(H265Start start) {
  switch (start) {
    case H265Start::kAnew:
      contexts_ = StartH265Contexts(table_, quantizer_);
      break;
    case H265Start::kAbove:
      contexts_ = kept_.above;
      break;
    case H265Start::kBefore:
      contexts_ = kept_.before;
      break;
  }
}

template <class Bits>
template <class Place>
H265Shape H265Syntax<Bits>::Shape(const Place &place, bool is_smallest,
                                  bool may_be_unequal, H265Shape value) {
  if (Decision(kH265Shape, value == H265Shape::kWhole)) {
    return H265Shape::kWhole;
  }
  if (place.is_intra) return H265Shape::kQuarters;
  bool has_rows = Decision(kH265Shape + 1, value == H265Shape::kRows ||
                                               value == H265Shape::kTop ||
                                               value == H265Shape::kBottom);
  H265Shape halves = has_rows ? H265Shape::kRows : H265Shape::kColumns;
  if (is_smallest) {
    if (has_rows || place.size == 3 ||
        Decision(kH265Shape + 2, value == H265Shape::kColumns)) {
      return halves;
    }
    return H265Shape::kQuarters;
  }
  if (!may_be_unequal || Decision(kH265Shape + 3, value == halves)) {
    return halves;
  }
  bool is_second =
      bits_.Bypass(value == H265Shape::kBottom || value == H265Shape::kRight);
  if (has_rows) return is_second ? H265Shape::kBottom : H265Shape::kTop;
  return is_second ? H265Shape::kRight : H265Shape::kLeft;
}

template <class Bits>
uint32_t H265Syntax<Bits>::PlainNumber(uint32_t order, uint32_t value) {
  uint32_t sum = 0;
  while (bits_.Bypass(value - sum >= uint32_t{1} << order)) {
    sum += uint32_t{1} << order;
    // No number of a stream is as long.
    if (++order > 24) {
      ok_ = false;
      return 0;
    }
  }
  return sum + PlainBits(order, value - sum);
}

template <class Bits>
template <class Place, class Part>
std::array<int32_t, 2> H265Syntax<Bits>::Motion(const Place &, const Part &,
                                                std::array<int32_t, 2> value) {
  std::array<uint32_t, 2> sizes = {static_cast<uint32_t>(std::abs(value[0])),
                                   static_cast<uint32_t>(std::abs(value[1]))};
  std::array<bool, 2> has = {};
  std::array<bool, 2> is_more = {};
  for (size_t i = 0; i < 2; ++i) has[i] = Decision(kH265Motion, sizes[i] > 0);
  for (size_t i = 0; i < 2; ++i) {
    if (has[i]) is_more[i] = Decision(kH265Motion + 1, sizes[i] > 1);
  }
  std::array<int32_t, 2> result = {};
  for (size_t i = 0; i < 2; ++i) {
    if (!has[i]) continue;
    uint32_t size = is_more[i] ? 2 + PlainNumber(1, sizes[i] - 2) : 1;
    result[i] = static_cast<int32_t>(size);
    if (bits_.Bypass(value[i] < 0)) result[i] = -result[i];
  }
  return result;
}

template <class Bits>
template <class Place>
int32_t H265Syntax<Bits>::QuantizerChange(const Place &, int32_t value) {
  auto size = static_cast<uint32_t>(std::abs(value));
  uint32_t i = 0;
  while (i < 5 && Decision(kH265Quantizer + (i > 0 ? 1 : 0), size > i)) ++i;
  if (i == 5) i += PlainNumber(0, size - 5);
  auto result = static_cast<int32_t>(i);
  if (result != 0 && bits_.Bypass(value < 0)) result = -result;
  return result;
}

template <class Bits>
uint32_t H265Syntax<Bits>::LastPrefix(uint32_t first, const H265Block &block,
                                      uint32_t value) {
  uint32_t size = block.size;
  bool is_chroma = block.plane != 0;
  uint32_t offset = is_chroma ? 15 : 3 * (size - 2) + ((size - 1) >> 2);
  uint32_t shift = is_chroma ? size - 2 : (size + 1) >> 2;
  uint32_t i = 0;
  while (i < 2 * size - 1 && Decision(first + offset + (i >> shift), value > i))
    ++i;
  return i;
}

template <class Bits>
uint32_t H265Syntax<Bits>::LastSuffix(uint32_t prefix, uint32_t value) {
  if (prefix < 4) return prefix;
  uint32_t bits = prefix / 2 - 1;
  uint32_t least = (2 + prefix % 2) << bits;
  return least + PlainBits(bits, value - least);
}

template <class Bits>
H265Spot H265Syntax<Bits>::Last(const H265Block &block, H265Spot value) {
  // If the columns are scanned one after the other, the two are swapped.
  bool is_swapped = block.scan == 2;
  if (is_swapped) std::swap(value.column, value.row);
  uint32_t column =
      LastPrefix(kH265LastColumn, block, H265PlacePrefix(value.column));
  uint32_t row = LastPrefix(kH265LastRow, block, H265PlacePrefix(value.row));
  column = LastSuffix(column, value.column);
  row = LastSuffix(row, value.row);
  if (is_swapped) std::swap(column, row);
  return SpotOfH265Block(block, column, row);
}

template <class Bits>
uint32_t H265Syntax<Bits>::SignificantContext(const H265Block &block,
                                              uint32_t column, uint32_t row,
                                              uint32_t near) {
  // ctxIdxMap
  static constexpr std::array<uint8_t, 16> kSmall = {0, 1, 4, 5, 2, 3, 4, 5,
                                                     6, 6, 8, 8, 7, 7, 8, 8};
  bool is_chroma = block.plane != 0;
  uint32_t first = kH265Significant + (is_chroma ? 27 : 0);
  if (block.size == 2) return first + kSmall[row * 4 + column];
  if (column + row == 0) return first;
  uint32_t x = column % 4;
  uint32_t y = row % 4;
  uint32_t context = 2;
  if (near == 0) {
    context = x + y == 0 ? 2 : x + y < 3 ? 1 : 0;
  } else if (near == 1) {
    context = y == 0 ? 2 : y == 1 ? 1 : 0;
  } else if (near == 2) {
    context = x == 0 ? 2 : x == 1 ? 1 : 0;
  }
  if (is_chroma) return first + context + (block.size == 3 ? 9 : 12);
  if (column >= 4 || row >= 4) context += 3;
  if (block.size == 3) return first + context + (block.scan == 0 ? 9 : 15);
  return first + context + 21;
}

template <class Bits>
uint32_t H265Syntax<Bits>::Rest(uint32_t rice, uint32_t value) {
  // Each step of the prefix is as large as those before it together, after the
  // first four.
  constexpr uint32_t kEqual = 4;
  uint32_t prefix = 0;
  uint32_t least = 0;
  uint32_t bits = rice;
  while (bits_.Bypass(value - least >= uint32_t{1} << bits)) {
    least += uint32_t{1} << bits;
    if (++prefix >= kEqual) ++bits;
    // No coefficient is as large.
    if (bits > 24) {
      ok_ = false;
      return 0;
    }
  }
  return least + PlainBits(bits, value - least);
}

template <class Bits>
void H265Syntax<Bits>::Levels(const H265Block &block, Square &square,
                              uint32_t set, uint32_t &over_one) {
  // Only so many have decisions of their own.
  constexpr uint32_t kMostOverOne = 8;
  bool is_chroma = block.plane != 0;
  uint32_t count = square.count;
  std::array<uint32_t, 16> wanted = {};
  for (uint32_t i = 0; i < count; ++i) {
    wanted[i] = static_cast<uint32_t>(std::abs(*square.at[i]));
  }
  std::array<uint32_t, 16> sizes;
  sizes.fill(1);
  // The first that is over 1.
  uint32_t first = kMostOverOne;
  over_one = 1;
  for (uint32_t i = 0; i < std::min(count, kMostOverOne); ++i) {
    uint32_t context = kH265OverOne + set * 4 + over_one + (is_chroma ? 16 : 0);
    if (Decision(context, wanted[i] > 1)) {
      over_one = 0;
      sizes[i] = 2;
      first = std::min(first, i);
    } else if (over_one > 0 && over_one < 3) {
      ++over_one;
    }
  }
  if (first < kMostOverOne &&
      Decision(kH265OverTwo + set + (is_chroma ? 4 : 0), wanted[first] > 2)) {
    sizes[first] = 3;
  }
  bool hides =
      block.hides_signs && square.numbers[0] - square.numbers[count - 1] > 3;
  std::array<bool, 16> are_negative = {};
  for (uint32_t i = 0; i < count - (hides ? 1 : 0); ++i) {
    are_negative[i] = bits_.Bypass(*square.at[i] < 0);
  }
  uint32_t rice = 0;
  uint32_t sum = 0;
  for (uint32_t i = 0; i < count; ++i) {
    // As large as the decisions can say.
    uint32_t most = i >= kMostOverOne ? 1 : i == first ? 3 : 2;
    if (sizes[i] == most) {
      sizes[i] += Rest(rice, wanted[i] - most);
      if (sizes[i] > 3U << rice) rice = std::min(rice + 1, 4U);
    }
    sum += sizes[i];
  }
  if (hides) {
    bool is_negative = sum % 2 == 1;
    // A slice has no way to say the other sign.
    if (!Bits::kReads && is_negative != (*square.at[count - 1] < 0)) {
      ok_ = false;
    }
    are_negative[count - 1] = is_negative;
  }
  for (uint32_t i = 0; i < count; ++i) {
    auto size = static_cast<int32_t>(sizes[i]);
    *square.at[i] = are_negative[i] ? -size : size;
  }
}

template <class Bits>
template <class Place>
void H265Syntax<Bits>::Coefficients(const Place &, H265Block &block,
                                    std::span<int32_t> values) {
  bool is_chroma = block.plane != 0;
  uint32_t size = block.size;
  if (block.may_skip_transform) {
    block.skips_transform = Decision(kH265SkipsTransform + (is_chroma ? 1 : 0),
                                     block.skips_transform);
  }
  H265Spot last;
  if constexpr (!Bits::kReads) last = LastOfH265Block(block, values);
  last = Last(block, last);
  const H265Scan &squares = kH265Scans[block.scan][size - 2];
  const H265Scan &spots = kH265Scans[block.scan][2];
  // Which squares have any, with one more to the right and below.
  std::array<std::array<bool, 9>, 9> has = {};
  uint32_t top = last.number / 16;
  uint32_t over_one = 1;
  for (uint32_t i = top + 1; i-- > 0;) {
    uint32_t column = squares.columns[i];
    uint32_t row = squares.rows[i];
    uint32_t near =
        (has[row][column + 1] ? 1U : 0U) + (has[row + 1][column] ? 2U : 0U);
    auto value_at = [&](uint32_t spot) -> int32_t & {
      return values[((row * 4 + spots.rows[spot]) << size) + column * 4 +
                    spots.columns[spot]];
    };
    bool is_coded = true;
    // Whether one of them must be, since the square says that it has any.
    bool has_none = false;
    if (i < top && i > 0) {
      if constexpr (!Bits::kReads) {
        is_coded = false;
        for (uint32_t j = 0; j < 16; ++j) is_coded |= value_at(j) != 0;
      }
      is_coded = Decision(
          kH265HasSquare + (near != 0 ? 1 : 0) + (is_chroma ? 2 : 0), is_coded);
      has_none = true;
    }
    has[row][column] = is_coded;
    if (!is_coded) continue;
    Square square;
    for (uint32_t j = i == top ? last.number % 16 + 1 : 16; j-- > 0;) {
      int32_t &value = value_at(j);
      bool is_last = i == top && j == last.number % 16;
      if (!is_last && (j > 0 || !has_none) &&
          !Decision(SignificantContext(block, column * 4 + spots.columns[j],
                                       row * 4 + spots.rows[j], near),
                    value != 0)) {
        continue;
      }
      has_none = false;
      square.at[square.count] = &value;
      square.numbers[square.count] = static_cast<uint8_t>(j);
      ++square.count;
    }
    if (square.count == 0) continue;
    uint32_t set = i == 0 || is_chroma ? 0 : 2;
    if (i != top && over_one == 0) ++set;
    Levels(block, square, set, over_one);
  }
}

}  // namespace refold

#endif  // REFOLD_H265_SYNTAX_H_
