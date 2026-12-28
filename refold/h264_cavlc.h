// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The syntax elements of a macroblock, as CAVLC codes them (ITU-T H.264, 7.3.4,
// 7.3.5, 9.1 and 9.2): H264Cavlc is a side of H264Walk (refold/h264_slice.h)
// with the methods of H264Syntax (refold/h264_syntax.h).
//
// CAVLC is the older of the two ways to code a slice, and all that the Baseline
// profile has. Here too each element is written down once for both directions.
#ifndef REFOLD_H264_CAVLC_H_
#define REFOLD_H264_CAVLC_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_cavlc_step.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"

namespace refold {

// Which of its codes comes next, or the code of a certain one.
class CavlcTable {
 public:
  constexpr CavlcTable() = default;
  // `codes` must outlive this.
  constexpr explicit CavlcTable(std::span<const CavlcEntry> codes)
      : codes_(codes), reader_(codes) {}

  constexpr bool is_right() const { return reader_.Reads(codes_); }
  CavlcRead Read(uint64_t window) const { return reader_.Read(window); }
  CavlcEntry CodeOf(uint32_t number) const {
    return number < codes_.size() ? codes_[number] : CavlcEntry{};
  }

 private:
  std::span<const CavlcEntry> codes_;
  CavlcReader reader_;
};

template <class Codes, size_t kCount>
constexpr std::array<CavlcTable, kCount> CavlcTablesOf(
    const std::array<Codes, kCount> &codes) {
  std::array<CavlcTable, kCount> tables;
  for (size_t i = 0; i < kCount; ++i) tables[i] = CavlcTable(codes[i]);
  return tables;
}
// This is the proof of the tables: what is read from any bits is written as
// these.
template <size_t kCount>
constexpr bool AreRight(const std::array<CavlcTable, kCount> &tables) {
  return std::ranges::all_of(
      tables, [](const CavlcTable &table) { return table.is_right(); });
}

inline constexpr auto kCavlcTokenTables = CavlcTablesOf(kCavlcTokens);
static_assert(AreRight(kCavlcTokenTables));
inline constexpr std::array<std::array<CavlcTable, 15>, 3> kCavlcZeroTables = {
    CavlcTablesOf(kCavlcZeros[0]), CavlcTablesOf(kCavlcZeros[1]),
    CavlcTablesOf(kCavlcZeros[2])};
static_assert(AreRight(kCavlcZeroTables[0]));
static_assert(AreRight(kCavlcZeroTables[1]));
static_assert(AreRight(kCavlcZeroTables[2]));
inline constexpr auto kCavlcRunTables = CavlcTablesOf(kCavlcRuns);
static_assert(AreRight(kCavlcRunTables));

// Where 8 or more coefficients are expected, 6 bits say how many there are,
// less 1, and how many ones; 3 stands for none.
inline constexpr uint32_t kFixedTokens = 5;

// The numbers of coded_block_pattern (table 9-4), which is a bit for each
// quarter with luma, plus 16 times what there is of chroma: for macroblocks
// with a mode for each block, and for those with motion.
inline constexpr std::array<std::array<uint8_t, 48>, 2> kCavlcPatterns = {
    {{3,  29, 30, 17, 31, 18, 37, 8,  32, 38, 19, 9,  20, 10, 11, 2,
      16, 33, 34, 21, 35, 22, 39, 4,  36, 40, 23, 5,  24, 6,  7,  1,
      41, 42, 43, 25, 44, 26, 46, 12, 45, 47, 27, 13, 28, 14, 15, 0},
     {0, 2,  3,  7,  4,  8,  17, 13, 5,  18, 9,  14, 10, 15, 16, 11,
      1, 32, 33, 36, 34, 37, 44, 40, 35, 45, 38, 41, 39, 42, 43, 19,
      6, 24, 25, 20, 26, 21, 46, 28, 27, 47, 22, 29, 23, 30, 31, 12}}};
// The same without chroma.
inline constexpr std::array<std::array<uint8_t, 16>, 2> kCavlcGrayPatterns = {
    {{1, 10, 11, 6, 12, 7, 14, 2, 13, 15, 8, 3, 9, 4, 5, 0},
     {0, 1, 2, 5, 3, 6, 14, 10, 4, 15, 7, 11, 8, 12, 13, 9}}};

// What is read as one of the numbers is written as that one.
template <size_t kSize>
constexpr bool HasEachOnce(const std::array<uint8_t, kSize> &numbers) {
  for (size_t i = 0; i < kSize; ++i) {
    if (std::ranges::count(numbers, i) != 1) return false;
  }
  return true;
}
static_assert(HasEachOnce(kCavlcPatterns[0]) && HasEachOnce(kCavlcPatterns[1]));
static_assert(HasEachOnce(kCavlcGrayPatterns[0]) &&
              HasEachOnce(kCavlcGrayPatterns[1]));

// Which pattern each number stands for.
template <size_t kSize>
consteval std::array<uint8_t, kSize> CavlcPatternsOf(
    const std::array<uint8_t, kSize> &numbers) {
  std::array<uint8_t, kSize> patterns = {};
  for (size_t i = 0; i < kSize; ++i) {
    patterns[numbers[i]] = static_cast<uint8_t>(i);
  }
  return patterns;
}

// The two directions, bit by bit. A code that was read is written as the same
// bits, so a slice that was read to its end is written again as it was, if only
// zeros come after its last 1.
class CavlcBitsIn {
 public:
  static constexpr bool kReads = true;
  // From bit `begin` of `data` on, which must outlive this.
  CavlcBitsIn(std::span<const uint8_t> data, size_t begin)
      : data_(data), position_(begin), end_(data.size() * 8) {
    auto last = std::ranges::find_if(data.rbegin(), data.rend(),
                                     [](uint8_t byte) { return byte != 0; });
    if (last == data.rend()) return;
    end_ = static_cast<size_t>(data.rend() - last) * 8 - 1 -
           static_cast<size_t>(std::countr_zero(*last));
  }

  uint32_t Bits(uint32_t count, uint32_t) {
    if (count == 0) return 0;
    auto bits = static_cast<uint32_t>(Window() >> (64 - count));
    position_ += count;
    return bits;
  }
  uint32_t Number(uint32_t) { return Take(ReadCavlcNumber(Window())); }
  uint32_t Level(uint32_t order, uint32_t) {
    return Take(ReadCavlcLevel(Window(), order));
  }
  uint32_t Code(const CavlcTable &table, uint32_t) {
    return Take(table.Read(Window()));
  }
  // Whether the slice ends here, with its stop bit.
  bool End(bool) {
    if (position_ != end_) return false;
    ++position_;
    has_ended_ = true;
    return true;
  }
  // The bits before samples, up to the next byte.
  uint8_t Padding(uint8_t) {
    // Only zeros come after the end.
    if (has_ended_) return 0;
    auto count = static_cast<uint32_t>((8 - position_ % 8) % 8);
    return static_cast<uint8_t>(Bits(count, 0));
  }
  void Bytes(std::span<uint8_t> bytes) {
    size_t from = std::min(position_ / 8, data_.size());
    size_t count = std::min(bytes.size(), data_.size() - from);
    std::ranges::copy(data_.subspan(from, count), bytes.begin());
    std::ranges::fill(bytes.subspan(count), uint8_t{0});
    position_ += bytes.size() * 8;
  }

  // How many bits of the data were read.
  size_t position() const { return position_; }
  // What was read is no slice.
  uint32_t Refuse() {
    is_wrong_ = true;
    return 0;
  }
  // Whether each code was one, and before the last 1 of the data.
  bool ok() const { return !is_wrong_ && position_ <= end_ + has_ended_; }
  // Whether more data might have made it right.
  bool ran_out() const { return position_ > end_ + has_ended_; }
  bool has_ended() const { return has_ended_; }

 private:
  // The next bits: kCavlcMostBits at least. Zeros come after the data.
  uint64_t Window() const {
    size_t at = position_ / 8;
    uint64_t window = 0;
    if (at + 8 <= data_.size()) [[likely]] {
      for (size_t i = 0; i < 8; ++i) window = window << 8 | data_[at + i];
    } else {
      for (size_t i = 0; i < 8; ++i) {
        window = window << 8 | (at + i < data_.size() ? data_[at + i] : 0U);
      }
    }
    return window << position_ % 8;
  }
  uint32_t Take(CavlcRead read) {
    if (read.length == 0) [[unlikely]] {
      // It may have been cut.
      if (position_ + kCavlcMostBits > data_.size() * 8) {
        position_ = data_.size() * 8 + 1;
      }
      is_wrong_ = true;
      return 0;
    }
    position_ += read.length;
    return read.value;
  }

  std::span<const uint8_t> data_;
  size_t position_;
  // Where the last 1 is: that of a slice is its stop bit.
  size_t end_;
  bool has_ended_ = false;
  bool is_wrong_ = false;
};

class CavlcBitsOut {
 public:
  static constexpr bool kReads = false;
  // Goes on after the first `begin` bits of `out`, which ends with their byte,
  // and must outlive this. Its other bits must be 0.
  CavlcBitsOut(std::vector<uint8_t> &out, size_t begin)
      : out_(out), count_(static_cast<uint32_t>(begin % 8)) {
    if (count_ == 0) return;
    last_ = uint64_t{out.back()} >> (8 - count_);
    out.pop_back();
  }

  uint32_t Bits(uint32_t count, uint32_t bits) {
    bits &= static_cast<uint32_t>((uint64_t{1} << count) - 1);
    Put({.bits = bits, .length = count});
    return bits;
  }
  uint32_t Number(uint32_t number) {
    if (number > kCavlcMostNumber) return Refuse();
    Put(WriteCavlcNumber(number));
    return number;
  }
  uint32_t Level(uint32_t order, uint32_t level) {
    if (level > CavlcMostLevel(order)) return Refuse();
    Put(WriteCavlcLevel(level, order));
    return level;
  }
  uint32_t Code(const CavlcTable &table, uint32_t number) {
    CavlcEntry code = table.CodeOf(number);
    if (code.length == 0) return Refuse();
    Put({.bits = code.bits, .length = code.length});
    return number;
  }
  bool End(bool has_ended) {
    if (!has_ended) return false;
    Put({.bits = 1, .length = 1});
    Bits((8 - count_) % 8, 0);
    has_ended_ = true;
    return true;
  }
  uint8_t Padding(uint8_t bits) {
    if (has_ended_) return 0;
    return static_cast<uint8_t>(Bits((8 - count_) % 8, bits));
  }
  void Bytes(std::span<const uint8_t> bytes) {
    out_.insert(out_.end(), bytes.begin(), bytes.end());
  }

  uint32_t Refuse() {
    is_wrong_ = true;
    return 0;
  }
  // Whether all of it could be written.
  bool ok() const { return !is_wrong_; }

 private:
  void Put(CavlcCode code) {
    last_ = last_ << code.length | code.bits;
    count_ += code.length;
    while (count_ >= 8) {
      count_ -= 8;
      out_.push_back(static_cast<uint8_t>(last_ >> count_));
    }
  }

  std::vector<uint8_t> &out_;
  // Those that make no byte yet are the lowest `count_` of these.
  uint64_t last_ = 0;
  uint32_t count_ = 0;
  bool has_ended_ = false;
  bool is_wrong_ = false;
};

template <class Bits>
class H264Cavlc {
 public:
  // Both must outlive this.
  H264Cavlc(Bits &bits, const H264ParameterSets::Slice &slice)
      : bits_(bits), slice_(slice), above_(slice.sequence.width) {}

  bool ok() const { return bits_.ok(); }

  // How many macroblocks are skipped comes before one that is not, or the end.
  bool Skipped(const H264Place &, uint32_t, bool value) {
    if constexpr (Bits::kReads) {
      if (!knows_skipped_) skipped_ = bits_.Number(0);
      knows_skipped_ = skipped_ > 0;
      if (skipped_ == 0) return false;
      --skipped_;
      return true;
    }
    if (value) {
      ++skipped_;
    } else {
      bits_.Number(skipped_);
      skipped_ = 0;
    }
    return value;
  }
  bool EndOfSlice(const H264Place &, bool value) {
    if constexpr (Bits::kReads) {
      return skipped_ == 0 && bits_.End(false);
    }
    if (value && skipped_ > 0) bits_.Number(skipped_);
    return bits_.End(value);
  }
  uint8_t Padding(uint8_t value) { return bits_.Padding(value); }
  void Samples(std::span<uint8_t> samples) { bits_.Bytes(samples); }
  bool Transform8x8(const H264Place &, uint32_t, bool value) {
    return Bit(value);
  }
  uint8_t Type(const H264Place &place, uint32_t near, uint8_t value);
  bool OnlyFirst(const H264Place &place, bool value);
  uint8_t QuarterType(const H264Place &, uint8_t value) {
    return static_cast<uint8_t>(std::min(bits_.Number(value), uint32_t{255}));
  }
  uint32_t Reference(const H264Place &place, uint32_t, uint32_t value) {
    // te(v)
    if (slice_.header.references[place.list] > 2) return bits_.Number(value);
    return Bit(value == 0) ? 0 : 1;
  }
  int32_t Motion(const H264Place &, uint32_t, uint32_t, int32_t value) {
    return Signed(value);
  }
  int8_t IntraMode(const H264Place &, int8_t value) {
    if (Bit(value < 0)) return -1;
    return static_cast<int8_t>(bits_.Bits(3, static_cast<uint32_t>(value)));
  }
  uint8_t ChromaMode(const H264Place &, uint32_t, uint8_t value) {
    return static_cast<uint8_t>(std::min(bits_.Number(value), uint32_t{255}));
  }
  // Which blocks have coefficients is one number, read with the first of them,
  // and written with the last.
  bool HasLuma(const H264Place &place, uint32_t near, bool value);
  uint8_t HasChroma(const H264Place &place, uint32_t near, uint32_t near_all,
                    uint8_t value);
  int32_t QuantizerChange(const H264Place &, bool, int32_t value) {
    return Signed(value);
  }
  void Levels(const H264Place &place, H264Block kind, uint32_t near,
              uint32_t rows, H264Levels &levels);

 private:
  // How many coefficients the last blocks of each row or column of a macroblock
  // have, of the last one that had any: whoever looks here has to know that
  // there are.
  struct Counts {
    std::array<uint8_t, 4> luma = {};
    std::array<std::array<uint8_t, 4>, 2> chroma = {};
  };

  bool Bit(bool value) { return bits_.Bits(1, value ? 1 : 0) != 0; }
  // se(v)
  int32_t Signed(int32_t value) {
    // Unsigned, as the least of all has no opposite.
    auto size = static_cast<uint32_t>(value);
    if (value < 0) size = 0U - size;
    uint32_t number = bits_.Number(value > 0    ? 2 * size - 1
                                   : size < 1U << 31 ? 2 * size
                                                     : UINT32_MAX);
    auto half = static_cast<int32_t>((number + 1) / 2);
    return number % 2 == 1 ? half : -half;
  }
  // me(v)
  uint32_t Pattern(bool is_intra, uint32_t pattern);
  // The coefficients of a block that has room for `spots`. `kind` is which of
  // the tables of zeros it takes, and `tokens` which of tokens.
  void Block(uint32_t tokens, uint32_t kind, uint32_t spots,
             H264Levels &levels);
  // The same of a 4x4 block of luma or chroma, which stands where `place` says.
  void Block4x4(const H264Place &place, uint32_t block, uint32_t spots,
                H264Levels &levels);
  // Which tokens it takes (9.2.1). `inside` says which blocks of the macroblock
  // are here already, beside those that the walk knows of.
  uint32_t Tokens(const H264Place &place, uint32_t column, uint32_t row,
                  uint32_t inside) const;

  Bits &bits_;
  const H264ParameterSets::Slice &slice_;
  // One that reads: how many are still to come. One that writes: how many came.
  uint32_t skipped_ = 0;
  // Whether that says that the next one is not skipped.
  bool knows_skipped_ = false;
  // Of a macroblock whose type is P_8x8ref0.
  bool only_first_ = false;
  // coded_block_pattern.
  uint32_t pattern_ = 0;
  Counts left_;
  // By column.
  std::vector<Counts> above_;
};

template <class Bits>
H264Cavlc(Bits &, const H264ParameterSets::Slice &) -> H264Cavlc<Bits>;

template <class Bits>
uint8_t H264Cavlc<Bits>::Type(const H264Place &, uint32_t, uint8_t value) {
  only_first_ = false;
  bool is_p = slice_.header.type == H264SliceType::kP;
  // Those of I come after those of the slice's own type.
  uint32_t own = is_p                                      ? 5
                 : slice_.header.type == H264SliceType::kB ? 23
                                                           : 0;
  // OnlyFirst() writes that one.
  if (!Bits::kReads && is_p && value == 3) return value;
  uint32_t number =
      bits_.Number(value >= kH264Intra ? value - kH264Intra + own : value);
  if (number >= own) {
    return static_cast<uint8_t>(
        std::min(number - own + kH264Intra, uint32_t{255}));
  }
  // P_8x8ref0
  only_first_ = is_p && number == 4;
  return static_cast<uint8_t>(only_first_ ? 3 : number);
}

template <class Bits>
bool H264Cavlc<Bits>::OnlyFirst(const H264Place &, bool value) {
  if constexpr (Bits::kReads) return only_first_;
  bits_.Number(value ? 4 : 3);
  return value;
}

template <class Bits>
uint32_t H264Cavlc<Bits>::Pattern(bool is_intra, uint32_t pattern) {
  size_t which = is_intra ? 0 : 1;
  auto pass = [&](const auto &numbers, const auto &patterns) -> uint32_t {
    uint32_t number = bits_.Number(numbers[pattern]);
    if (number >= patterns.size()) return bits_.Refuse();
    return patterns[number];
  };
  if (slice_.sequence.chroma == 0) {
    static constexpr std::array<std::array<uint8_t, 16>, 2> kPatterns = {
        CavlcPatternsOf(kCavlcGrayPatterns[0]),
        CavlcPatternsOf(kCavlcGrayPatterns[1])};
    return pass(kCavlcGrayPatterns[which], kPatterns[which]);
  }
  static constexpr std::array<std::array<uint8_t, 48>, 2> kPatterns = {
      CavlcPatternsOf(kCavlcPatterns[0]), CavlcPatternsOf(kCavlcPatterns[1])};
  return pass(kCavlcPatterns[which], kPatterns[which]);
}

template <class Bits>
bool H264Cavlc<Bits>::HasLuma(const H264Place &place, uint32_t, bool value) {
  bool is_intra = place.now->is_intra();
  if constexpr (Bits::kReads) {
    if (place.block == 0) pattern_ = Pattern(is_intra, 0);
    return (pattern_ >> place.block & 1) != 0;
  }
  if (place.block == 0) pattern_ = 0;
  pattern_ |= (value ? 1U : 0U) << place.block;
  if (place.block == 3 && slice_.sequence.chroma == 0) {
    Pattern(is_intra, pattern_);
  }
  return value;
}

template <class Bits>
uint8_t H264Cavlc<Bits>::HasChroma(const H264Place &place, uint32_t, uint32_t,
                                   uint8_t value) {
  if constexpr (Bits::kReads) return static_cast<uint8_t>(pattern_ / 16);
  Pattern(place.now->is_intra(), pattern_ + 16U * value);
  return value;
}

template <class Bits>
uint32_t H264Cavlc<Bits>::Tokens(const H264Place &place, uint32_t column,
                                 uint32_t row, uint32_t inside) const {
  uint32_t plane = place.plane;
  uint32_t columns = plane == 0 ? 4 : 2;
  uint32_t rows = plane == 0 || slice_.sequence.chroma == 2 ? 4 : 2;
  uint32_t at = row * columns + column;
  // -1 for one that is not there.
  auto count = [&](const H264Macroblock *other, uint32_t block,
                   const Counts &counts, uint32_t edge) -> int32_t {
    if (other == nullptr) return -1;
    if (other->type == kH264Samples) return 16;
    uint32_t has = other->has_ac[plane];
    if (other == place.now) has |= inside;
    if ((has >> block & 1) == 0) return 0;
    return plane == 0 ? counts.luma[edge] : counts.chroma[plane - 1][edge];
  };
  int32_t left = count(column > 0 ? place.now : place.left,
                       column > 0 ? at - 1 : at + columns - 1, left_, row);
  int32_t above = count(row > 0 ? place.now : place.above,
                        row > 0 ? at - columns : at + (rows - 1) * columns,
                        above_[place.macroblock % above_.size()], column);
  int32_t near = left < 0    ? std::max(above, 0)
                 : above < 0 ? left
                             : (left + above + 1) / 2;
  return near < 2 ? 0 : near < 4 ? 1 : near < 8 ? 2 : kFixedTokens;
}

template <class Bits>
void H264Cavlc<Bits>::Block(uint32_t tokens, uint32_t kind, uint32_t spots,
                            H264Levels &levels) {
  uint32_t count = levels.count;
  uint32_t ones = 0;
  while (ones < std::min(count, uint32_t{3}) && levels.sizes[ones] == 1) ++ones;
  if (tokens == kFixedTokens) {
    uint32_t bits = bits_.Bits(6, count == 0 ? 3 : (count - 1) * 4 + ones);
    count = bits == 3 ? 0 : bits / 4 + 1;
    ones = bits == 3 ? 0 : bits % 4;
  } else {
    uint32_t token = bits_.Code(kCavlcTokenTables[tokens], count * 4 + ones);
    count = token / 4;
    ones = token % 4;
  }
  if (count > spots || ones > count) bits_.Refuse();
  if (count == 0 || count > spots) return;

  std::array<uint32_t, 16> sizes;
  uint32_t signs = 0;
  uint32_t order = count > 10 && ones < 3 ? 1 : 0;
  for (uint32_t i = 0; i < count; ++i) {
    bool is_negative = !Bits::kReads && levels.IsNegative(i);
    uint32_t size = 1;
    if (i < ones) {
      is_negative = Bit(is_negative);
    } else {
      // The first is not 1, or it would be one of the ones.
      uint32_t least = i == ones && ones < 3 ? 2 : 0;
      uint32_t level = 0;
      if constexpr (!Bits::kReads) {
        level = 2 * levels.sizes[i] - 2 + (is_negative ? 1 : 0) - least;
      }
      level = bits_.Level(order, level) + least;
      size = level / 2 + 1;
      is_negative = level % 2 == 1;
      order = std::max(order, uint32_t{1});
      if (size > uint32_t{3} << (order - 1) && order < kCavlcMostOrder) ++order;
    }
    sizes[i] = size;
    signs |= (is_negative ? 1U : 0U) << i;
  }

  uint32_t zeros = Bits::kReads ? 0 : levels.spots[0] + 1U - count;
  if (count < spots) {
    zeros = bits_.Code(kCavlcZeroTables[kind][count - 1], zeros);
    if (zeros + count > spots) {
      bits_.Refuse();
      return;
    }
  }
  uint32_t spot = zeros + count - 1;
  for (uint32_t i = 0; i < count; ++i) {
    if constexpr (Bits::kReads) {
      levels.Add(spot, sizes[i], (signs >> i & 1) != 0);
    }
    if (i + 1 == count) break;
    if (zeros > 0) {
      uint32_t run = 0;
      if constexpr (!Bits::kReads) {
        run = uint32_t{levels.spots[i]} - levels.spots[i + 1] - 1;
      }
      run = bits_.Code(kCavlcRunTables[std::min(zeros, uint32_t{7}) - 1], run);
      if (run > zeros) {
        bits_.Refuse();
        return;
      }
      zeros -= run;
      spot -= run;
    }
    --spot;
  }
}

template <class Bits>
void H264Cavlc<Bits>::Block4x4(const H264Place &place, uint32_t block,
                               uint32_t spots, H264Levels &levels) {
  bool is_luma = place.plane == 0;
  uint32_t column = is_luma ? kH264Columns[block] : block % 2;
  uint32_t row = is_luma ? kH264Rows[block] : block / 2;
  // The walk does not know yet of those before it in its 8x8 block.
  uint32_t inside =
      block == place.block ? 0 : 0x33U << (row / 2 * 8 + column / 2 * 2);
  Block(Tokens(place, column, row, inside), 0, spots, levels);
  auto count = static_cast<uint8_t>(levels.count);
  Counts &above = above_[place.macroblock % above_.size()];
  (is_luma ? left_.luma[row] : left_.chroma[place.plane - 1][row]) = count;
  (is_luma ? above.luma[column] : above.chroma[place.plane - 1][column]) =
      count;
}

template <class Bits>
void H264Cavlc<Bits>::Levels(const H264Place &place, H264Block kind, uint32_t,
                             uint32_t rows, H264Levels &levels) {
  uint32_t spots = H264SpotsOf(kind, rows);
  if (kind == H264Block::kLumaDc) {
    Block(Tokens(place, 0, 0, 0), 0, spots, levels);
    return;
  }
  if (kind == H264Block::kChromaDc) {
    uint32_t which = rows / 2 - 1;
    Block(kCavlcChromaTokens + which, 1 + which, spots, levels);
    return;
  }
  if (kind != H264Block::kLuma8x8) {
    Block4x4(place, place.block, spots, levels);
    return;
  }
  // Each of four 4x4 blocks has every fourth coefficient (7.3.5.3.2).
  std::array<H264Levels, 4> parts;
  for (uint32_t i = 0; i < levels.count; ++i) {
    parts[levels.spots[i] % 4].Add(levels.spots[i] / 4U, levels.sizes[i],
                                   levels.IsNegative(i));
  }
  for (uint32_t i = 0; i < 4; ++i) {
    Block4x4(place, place.block + i, 16, parts[i]);
  }
  if constexpr (Bits::kReads) {
    std::array<uint32_t, 4> next = {};
    for (uint32_t spot = 64; spot-- > 0;) {
      const H264Levels &part = parts[spot % 4];
      uint32_t &at = next[spot % 4];
      if (at == part.count || part.spots[at] != spot / 4) continue;
      levels.Add(spot, part.sizes[at], part.IsNegative(at));
      ++at;
    }
  }
}

}  // namespace refold

#endif  // REFOLD_H264_CAVLC_H_
