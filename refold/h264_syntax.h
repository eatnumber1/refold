// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The syntax elements of a macroblock, as CABAC codes them (ITU-T H.264, 9.3.2
// and 9.3.3.1).
//
// Each is written down once for both directions: a function gets the value to
// write, which one that reads ignores, and returns the value that was read or
// written. For a value that no stream has, a writer writes another.
#ifndef REFOLD_H264_SYNTAX_H_
#define REFOLD_H264_SYNTAX_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "refold/h264_cabac.h"
#include "refold/h264_contexts.h"
#include "refold/h264_headers.h"

namespace refold {

// The types of macroblock: those of P (table 7-13) or of B (table 7-14) as they
// are numbered there, and from kH264Intra on those of I (table 7-11): 0 has a
// mode for each block, 1 to 24 one for all of it, and 25 has samples (PCM).
inline constexpr uint8_t kH264Intra = 32;
inline constexpr uint8_t kH264Samples = kH264Intra + 25;
inline constexpr uint8_t kH264Skipped = 60;

// Where an element stands (refold/h264_slice.h). CABAC has no use for it.
struct H264Place;

// The kinds of block that have coefficients (ctxBlockCat).
enum class H264Block : uint8_t {
  kLumaDc,
  kLumaAc,
  kLuma4x4,
  kChromaDc,
  kChromaAc,
  kLuma8x8,
};

// How many coefficients a block has room for. `rows` is how many rows of 4x4
// blocks the chroma has.
constexpr uint32_t H264SpotsOf(H264Block kind, uint32_t rows) {
  switch (kind) {
    case H264Block::kLumaDc:
    case H264Block::kLuma4x4:
      return 16;
    case H264Block::kLumaAc:
    case H264Block::kChromaAc:
      return 15;
    case H264Block::kChromaDc:
      return rows * 2;
    case H264Block::kLuma8x8:
      return 64;
  }
}

// The coefficients of a block that are not 0, from the last one in scanning
// order to the first.
struct H264Levels {
  static constexpr uint32_t kMost = 64;

  uint32_t count = 0;
  // Which are negative: a bit for each, the lowest for the last one.
  uint64_t signs = 0;
  // Only the first `count` of these are set.
  std::array<uint8_t, kMost> spots;
  std::array<uint32_t, kMost> sizes;

  // Each stands before those that are here. `size` is not 0.
  void Add(uint32_t spot, uint32_t size, bool is_negative) {
    spots[count] = static_cast<uint8_t>(spot);
    sizes[count] = size;
    signs |= uint64_t{is_negative} << count;
    ++count;
  }
  bool IsNegative(uint32_t i) const { return (signs >> i & 1) != 0; }

  // From and to all of a block in scanning order. Those that are not here are
  // left as they are.
  void TakeFrom(std::span<const int32_t> values) {
    for (size_t i = values.size(); i-- > 0;) {
      int32_t value = values[i];
      if (value == 0) continue;
      auto size = static_cast<uint32_t>(value);
      Add(static_cast<uint32_t>(i), value < 0 ? 0U - size : size, value < 0);
    }
  }
  void PutInto(std::span<int32_t> values) const {
    for (uint32_t i = 0; i < count; ++i) {
      auto size = static_cast<int32_t>(sizes[i]);
      values[spots[i]] = IsNegative(i) ? -size : size;
    }
  }
};

// The standard's contexts for the coefficients of an 8x8 block of a frame
// (table 9-43), by the place in scanning order.
inline constexpr std::array<uint8_t, 63> kH264Significant8x8 = {
    0,  1,  2,  3,  4,  5,  5,  4, 4,  3,  3,  4,  4,  4,  5, 5,
    4,  4,  4,  4,  3,  3,  6,  7, 7,  7,  8,  9,  10, 9,  8, 7,
    7,  6,  11, 12, 13, 11, 6,  7, 8,  9,  14, 10, 9,  8,  6, 11,
    12, 13, 11, 6,  9,  14, 10, 9, 11, 12, 13, 11, 14, 10, 12};
inline constexpr std::array<uint8_t, 63> kH264Last8x8 = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4,
    4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8};

// The two directions of the arithmetic coder behind one interface.
class H264BitsIn {
 public:
  static constexpr bool kReads = true;
  // `data` must outlive this.
  explicit H264BitsIn(std::span<const uint8_t> data)
      : data_(data), reader_(data) {}
  bool Decision(CabacContext &context, bool) {
    return reader_.Decision(context);
  }
  bool Bypass(bool) { return reader_.Bypass(); }
  bool Terminate(bool) {
    bool has_ended = reader_.Terminate();
    if (has_ended && !reader_.ends_right()) is_exact_ = false;
    return has_ended;
  }
  // The bits after the end of a codeword, up to the next byte.
  uint8_t Padding(uint8_t) {
    size_t bits = position();
    if (bits % 8 == 0 || bits / 8 >= data_.size()) return 0;
    return static_cast<uint8_t>(data_[bits / 8] & (0xFFU >> bits % 8));
  }
  // The bytes that come after those, before the next codeword.
  void Bytes(std::span<uint8_t> bytes) {
    size_t from = std::min((position() + 7) / 8, data_.size());
    size_t count = std::min(bytes.size(), data_.size() - from);
    std::ranges::copy(data_.subspan(from, count), bytes.begin());
    std::ranges::fill(bytes.subspan(count), uint8_t{0});
    start_ = from + bytes.size();
    reader_ = CabacReader(data_.subspan(from + count));
  }
  // How many bits of the data were read. More than it has if it ended too
  // early.
  size_t position() const { return start_ * 8 + reader_.position(); }
  // Whether all that was read was there.
  bool ok() const { return position() <= data_.size() * 8; }
  // Whether H264BitsOut makes the same bytes again of what was read, up to the
  // last codeword's end and its padding.
  bool is_exact() const { return is_exact_; }

 private:
  std::span<const uint8_t> data_;
  // Where the reader began, in bytes.
  size_t start_ = 0;
  bool is_exact_ = true;
  CabacReader reader_;
};

class H264BitsOut {
 public:
  static constexpr bool kReads = false;
  // `out` must outlive this.
  explicit H264BitsOut(std::vector<uint8_t> &out) : out_(out), writer_(out) {}
  bool Decision(CabacContext &context, bool bit) {
    writer_->Decision(context, bit);
    return bit;
  }
  bool Bypass(bool bit) {
    writer_->Bypass(bit);
    return bit;
  }
  bool Terminate(bool bit) {
    writer_->Terminate(bit);
    return bit;
  }
  // Returns only those of `bits` that stand after the end of the codeword,
  // whose last bit is always 1.
  uint8_t Padding(uint8_t bits) {
    uint32_t last = out_.back();
    bits &= static_cast<uint8_t>((last & (~last + 1)) - 1);
    out_.back() |= bits;
    return bits;
  }
  void Bytes(std::span<const uint8_t> bytes) {
    out_.insert(out_.end(), bytes.begin(), bytes.end());
    writer_.emplace(out_);
  }
  // How many bits were written, up to the end of the last codeword's byte.
  size_t position() const { return out_.size() * 8; }

 private:
  std::vector<uint8_t> &out_;
  std::optional<CabacWriter> writer_;
};

template <class Bits>
class H264Syntax {
 public:
  // `bits` must outlive this.
  H264Syntax(Bits &bits, const H264SliceHeader &header)
      : bits_(bits),
        contexts_(StartH264Contexts(header.context_table, header.quantizer)),
        type_(header.type) {}

  // Of one that reads: false once the data ended too early, or a number was
  // longer than any that a stream may have.
  bool ok() const { return ok_ && bits_.ok(); }

  // `near` in each of these is ctxIdxInc, which follows from the macroblocks
  // to the left and above.
  bool Skipped(const H264Place &, uint32_t near, bool value) {
    return Decision((is_b() ? 24 : 11) + near, value);
  }
  bool EndOfSlice(const H264Place &, bool value) {
    return bits_.Terminate(value);
  }
  // The bits that fill the last byte before samples, and at the end of the
  // slice. They should be 0, but x264 sets the last of them in some slices.
  uint8_t Padding(uint8_t value) { return bits_.Padding(value); }
  // Those of a macroblock of type kH264Samples, after its type and padding.
  void Samples(std::span<uint8_t> samples) { bits_.Bytes(samples); }
  bool Transform8x8(const H264Place &, uint32_t near, bool value) {
    return Decision(399 + near, value);
  }
  uint8_t Type(const H264Place &, uint32_t near, uint8_t value);
  // Whether the quarters of a macroblock of type 3 of P all refer to the first
  // picture, and none says so. Only CAVLC has that.
  static bool OnlyFirst(const H264Place &, bool) { return false; }
  // Of a quarter of a macroblock (tables 7-17 and 7-18).
  uint8_t QuarterType(const H264Place &, uint8_t value);
  uint32_t Reference(const H264Place &, uint32_t near, uint32_t value);
  // One coordinate of a motion vector, less what was predicted.
  int32_t Motion(const H264Place &, uint32_t coordinate, uint32_t near,
                 int32_t value);
  // The mode of a block, or -1 for the one that was predicted.
  int8_t IntraMode(const H264Place &, int8_t value);
  uint8_t ChromaMode(const H264Place &, uint32_t near, uint8_t value);
  bool HasLuma(const H264Place &, uint32_t near, bool value) {
    return Decision(73 + near, value);
  }
  // 0 for none, 1 for only the DC coefficients, 2 for all.
  uint8_t HasChroma(const H264Place &, uint32_t near, uint32_t near_all,
                    uint8_t value);
  int32_t QuantizerChange(const H264Place &, bool after_change, int32_t value);
  // The coefficients of a block. One that reads gets none in `levels`. `rows`
  // is how many rows of 4x4 blocks the chroma has.
  void Levels(const H264Place &, H264Block kind, uint32_t near, uint32_t rows,
              H264Levels &levels);

 private:
  bool is_b() const { return type_ == H264SliceType::kB; }
  bool Decision(uint32_t context, bool bit) {
    return bits_.Decision(contexts_[context], bit);
  }
  // Takes a decision for each of the last `count` bits of `value`.
  uint32_t DecideBits(uint32_t context, uint32_t count, uint32_t value) {
    uint32_t result = 0;
    while (count-- > 0) {
      result = result << 1 |
               (Decision(context, (value >> count & 1) != 0) ? uint32_t{1}
                                                             : uint32_t{0});
    }
    return result;
  }
  // The end of a number that is coded in unary first (9.3.2.3).
  int32_t Suffix(uint32_t order, int32_t value);
  // The types of I, whose contexts begin at `first`.
  uint8_t IntraType(uint32_t first, uint8_t value);
  // The same after the first decision, which said that it is not type 0.
  uint8_t WholeIntraType(uint32_t first, bool is_i, uint8_t value);

  Bits &bits_;
  H264Contexts contexts_;
  H264SliceType type_;
  bool ok_ = true;
};

template <class Bits>
H264Syntax(Bits &, const H264SliceHeader &) -> H264Syntax<Bits>;

// The largest coefficient that can be read or written: Suffix says why.
inline constexpr int32_t kH264MostCoefficient = 15 + (1 << 25) - 2;

template <class Bits>
int32_t H264Syntax<Bits>::Suffix(uint32_t order, int32_t value) {
  int32_t sum = 0;
  while (bits_.Bypass(value - sum >= int32_t{1} << order)) {
    sum += int32_t{1} << order;
    if (++order > 24) {
      ok_ = false;
      return 0;
    }
  }
  int32_t rest = 0;
  while (order-- > 0) {
    bool bit = bits_.Bypass(((value - sum) >> order & 1) != 0);
    rest = rest * 2 + (bit ? 1 : 0);
  }
  return sum + rest;
}

template <class Bits>
uint8_t H264Syntax<Bits>::WholeIntraType(uint32_t first, bool is_i,
                                         uint8_t value) {
  if (bits_.Terminate(value == kH264Samples)) return kH264Samples;
  // 12 with all luma or without, of 4 modes for each of 3 kinds of chroma.
  uint32_t number = uint32_t{value} - kH264Intra - 1;
  uint32_t own = is_i ? 1 : 0;
  uint32_t result = 0;
  if (Decision(first + 1, number >= 12)) result += 12;
  if (Decision(first + 2, number % 12 >= 4)) {
    result += Decision(first + 2 + own, number % 12 >= 8) ? 8 : 4;
  }
  result += 2 * DecideBits(first + 3 + own, 1, number % 4 >> 1);
  result += DecideBits(first + 3 + 2 * own, 1, number);
  return static_cast<uint8_t>(kH264Intra + 1 + result);
}

template <class Bits>
uint8_t H264Syntax<Bits>::IntraType(uint32_t first, uint8_t value) {
  if (!Decision(first, value != kH264Intra)) return kH264Intra;
  return WholeIntraType(first, false, value);
}

template <class Bits>
uint8_t H264Syntax<Bits>::Type(const H264Place &, uint32_t near,
                               uint8_t value) {
  if (type_ == H264SliceType::kI) {
    if (!Decision(3 + near, value != kH264Intra)) return kH264Intra;
    return WholeIntraType(5, true, value);
  }
  if (!is_b()) {
    if (Decision(14, value >= kH264Intra)) return IntraType(17, value);
    if (!Decision(15, value == 1 || value == 2)) {
      return Decision(16, value == 3) ? 3 : 0;
    }
    return Decision(17, value == 1) ? 1 : 2;
  }
  if (!Decision(27 + near, value != 0)) return 0;
  if (!Decision(30, value > 2)) return Decision(32, value == 2) ? 2 : 1;
  // The next 4 bits: 0 to 7 for the types 3 to 10, 8 to 12 for two each of the
  // types 12 to 21, and one for each of the others.
  uint32_t code = value >= kH264Intra ? 13
                  : value == 11       ? 14
                  : value == 22       ? 15
                  : value < 11        ? value - 3U
                                      : (value + 4U) / 2;
  code = DecideBits(31, 1, code >> 3) << 3 | DecideBits(32, 3, code);
  if (code < 8) return static_cast<uint8_t>(code + 3);
  if (code == 13) return IntraType(32, value);
  if (code == 14) return 11;
  if (code == 15) return 22;
  return static_cast<uint8_t>(code * 2 + DecideBits(32, 1, value) - 4);
}

template <class Bits>
uint8_t H264Syntax<Bits>::QuarterType(const H264Place &, uint8_t value) {
  if (!is_b()) {
    if (Decision(21, value == 0)) return 0;
    if (!Decision(22, value != 1)) return 1;
    return Decision(23, value == 2) ? 2 : 3;
  }
  if (!Decision(36, value != 0)) return 0;
  if (!Decision(37, value > 2)) return Decision(39, value == 2) ? 2 : 1;
  uint32_t first = 3;
  if (Decision(38, value > 6)) {
    if (Decision(39, value > 10)) return Decision(39, value == 12) ? 12 : 11;
    first = 7;
  }
  return static_cast<uint8_t>(first + DecideBits(39, 2, value - first));
}

template <class Bits>
uint32_t H264Syntax<Bits>::Reference(const H264Place &, uint32_t near,
                                     uint32_t value) {
  uint32_t result = 0;
  while (result < 32 && Decision(54 + near, value > result)) {
    ++result;
    near = near < 4 ? 4 : 5;
  }
  return result;
}

template <class Bits>
int32_t H264Syntax<Bits>::Motion(const H264Place &, uint32_t coordinate,
                                 uint32_t near, int32_t value) {
  uint32_t first = coordinate == 0 ? 40 : 47;
  int32_t size = std::abs(value);
  if (!Decision(first + near, size > 0)) return 0;
  int32_t result = 1;
  uint32_t context = 3;
  while (result < 9 && Decision(first + context, size > result)) {
    context = std::min(context + 1, uint32_t{6});
    ++result;
  }
  if (result == 9) result += Suffix(3, size - 9);
  return bits_.Bypass(value < 0) ? -result : result;
}

template <class Bits>
int8_t H264Syntax<Bits>::IntraMode(const H264Place &, int8_t value) {
  if (Decision(68, value < 0)) return -1;
  // The last bit comes first.
  uint32_t mode = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    mode |= DecideBits(69, 1, static_cast<uint32_t>(value) >> i) << i;
  }
  return static_cast<int8_t>(mode);
}

template <class Bits>
uint8_t H264Syntax<Bits>::ChromaMode(const H264Place &, uint32_t near,
                                     uint8_t value) {
  if (!Decision(64 + near, value > 0)) return 0;
  if (!Decision(67, value > 1)) return 1;
  return Decision(67, value > 2) ? 3 : 2;
}

template <class Bits>
uint8_t H264Syntax<Bits>::HasChroma(const H264Place &, uint32_t near,
                                    uint32_t near_all, uint8_t value) {
  if (!Decision(77 + near, value > 0)) return 0;
  return Decision(81 + near_all, value > 1) ? 2 : 1;
}

template <class Bits>
int32_t H264Syntax<Bits>::QuantizerChange(const H264Place &, bool after_change,
                                          int32_t value) {
  // 1, -1, 2, -2 and so on.
  int32_t code = value > 0 ? 2 * value - 1 : -2 * value;
  int32_t result = 0;
  uint32_t context = after_change ? 1 : 0;
  // No stream has as many.
  while (result < 200 && Decision(60 + context, code > result)) {
    context = context < 2 ? 2 : 3;
    ++result;
  }
  return result % 2 == 1 ? (result + 1) / 2 : -(result / 2);
}

template <class Bits>
void H264Syntax<Bits>::Levels(const H264Place &, H264Block kind, uint32_t near,
                              uint32_t rows, H264Levels &levels) {
  // The first contexts of each kind but the last, less those of the first.
  static constexpr std::array<uint32_t, 5> kPlaces = {0, 15, 29, 44, 47};
  static constexpr std::array<uint32_t, 5> kSizes = {0, 10, 20, 30, 39};
  bool is_8x8 = kind == H264Block::kLuma8x8;
  auto number = static_cast<size_t>(kind);
  if (!is_8x8 && !Decision(static_cast<uint32_t>(85 + 4 * number) + near,
                           levels.count > 0)) {
    return;
  }
  uint32_t significant = is_8x8 ? 402 : 105 + kPlaces[number];
  uint32_t ends = is_8x8 ? 417 : 166 + kPlaces[number];
  uint32_t last = H264SpotsOf(kind, rows) - 1;
  // Of one that writes, how many of them are not written yet. One that reads
  // gets the spots the wrong way round.
  uint32_t left = levels.count;
  std::array<uint8_t, 64> spots;
  uint32_t count = 0;
  bool ended = false;
  for (uint32_t i = 0; i < last; ++i) {
    uint32_t place = i;
    uint32_t end_place = i;
    if (is_8x8) {
      place = kH264Significant8x8[i];
      end_place = kH264Last8x8[i];
    } else if (kind == H264Block::kChromaDc) {
      place = end_place = std::min(i / (rows / 2), uint32_t{2});
    }
    bool is_here = !Bits::kReads && levels.spots[left - 1] == i;
    if (!Decision(significant + place, is_here)) continue;
    if constexpr (!Bits::kReads) --left;
    spots[count++] = static_cast<uint8_t>(i);
    ended = Decision(ends + end_place, left == 0);
    if (ended) break;
  }
  if (!ended) spots[count++] = static_cast<uint8_t>(last);

  uint32_t sizes = is_8x8 ? 426 : 227 + kSizes[number];
  uint32_t most_above = kind == H264Block::kChromaDc ? 3 : 4;
  uint32_t ones = 0;
  uint32_t above = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t size = Bits::kReads ? 0 : levels.sizes[i];
    uint32_t result = 1;
    uint32_t context = above > 0 ? 0 : std::min(1 + ones, uint32_t{4});
    if (Decision(sizes + context, size > 1)) {
      context = 5 + std::min(above, most_above);
      result = 2;
      while (result < 15 && Decision(sizes + context, size > result)) ++result;
      if (result == 15) {
        result += static_cast<uint32_t>(
            Suffix(0, static_cast<int32_t>(size) - 15));
      }
      ++above;
    } else {
      ++ones;
    }
    bool is_negative = bits_.Bypass(!Bits::kReads && levels.IsNegative(i));
    if constexpr (Bits::kReads) {
      levels.Add(spots[count - 1 - i], result, is_negative);
    }
  }
}

}  // namespace refold

#endif  // REFOLD_H264_SYNTAX_H_
