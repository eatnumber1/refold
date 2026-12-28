// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The codes of H.264's CAVLC (ITU-T H.264, 9.1 and 9.2), each read and written
// by a function without a loop, for the proof
// (refold/core/proof/cavlc_step_proof.cc). They leave a coder nothing to
// choose: whatever bits a code is read from, it is written as just these.
#ifndef REFOLD_H264_CAVLC_STEP_H_
#define REFOLD_H264_CAVLC_STEP_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

// What was read, and of how many bits. Of 0 bits if there is no such code.
struct CavlcRead {
  uint32_t value = 0;
  uint32_t length = 0;
};
// The bits of a code, and how many they are.
struct CavlcCode {
  uint64_t bits = 0;
  uint32_t length = 0;
};

// The functions that read get the next 64 bits, the first of them the highest.
// They use this many at most. For the proof, those that do the work are given
// how many zeros the code begins with: a shift by a number that crux knows is
// much easier for it.
inline constexpr uint32_t kCavlcMostBits = 57;

// ue(v). No stream has as large a number as those that are not read.
inline constexpr uint32_t kCavlcMostNumberZeros = 28;
inline constexpr uint32_t kCavlcMostNumber =
    (uint32_t{2} << kCavlcMostNumberZeros) - 2;

constexpr CavlcRead CavlcNumberAfter(uint64_t window, uint32_t zeros) {
  uint32_t length = 2 * zeros + 1;
  return {.value = static_cast<uint32_t>(window >> (64 - length)) - 1,
          .length = length};
}
constexpr CavlcRead ReadCavlcNumber(uint64_t window) {
  auto zeros = static_cast<uint32_t>(std::countl_zero(window));
  if (zeros > kCavlcMostNumberZeros) return {};
  return CavlcNumberAfter(window, zeros);
}

constexpr uint32_t CavlcNumberZeros(uint32_t number) {
  return static_cast<uint32_t>(std::bit_width(number + 1)) - 1;
}
// Of a number up to kCavlcMostNumber.
constexpr CavlcCode WriteCavlcNumber(uint32_t number) {
  return {.bits = uint64_t{number} + 1,
          .length = 2 * CavlcNumberZeros(number) + 1};
}

// The size and sign of a coefficient together (levelCode in 9.2.2.1), without
// the 2 that may be left out of the first. `order` is suffixLength, at most 6.
inline constexpr uint32_t kCavlcMostOrder = 6;
// The first number whose code has 15 zeros. The codes from there on have 12
// more bits, and one more for each further zero.
constexpr uint32_t CavlcLongLevels(uint32_t order) {
  return order == 0 ? 30 : uint32_t{15} << order;
}
inline constexpr uint32_t kCavlcMostZeros = 29;
constexpr uint32_t CavlcMostLevel(uint32_t order) {
  return CavlcLongLevels(order) + (uint32_t{2} << (kCavlcMostZeros - 3)) -
         4096 - 1;
}
// How many bits come after so many zeros and the 1.
constexpr uint32_t CavlcLevelBits(uint32_t zeros, uint32_t order) {
  return zeros >= 15 ? zeros - 3 : zeros == 14 && order == 0 ? 4 : order;
}
// The number that has zeros in those.
constexpr uint32_t CavlcLevelFrom(uint32_t zeros, uint32_t order) {
  if (zeros < 15) return zeros << order;
  return CavlcLongLevels(order) + (uint32_t{1} << (zeros - 3)) - 4096;
}

constexpr CavlcRead CavlcLevelAfter(uint64_t window, uint32_t zeros,
                                    uint32_t order) {
  uint32_t bits = CavlcLevelBits(zeros, order);
  auto rest = static_cast<uint32_t>(window << (zeros + 1) >> 1 >> (63 - bits));
  return {.value = CavlcLevelFrom(zeros, order) + rest,
          .length = zeros + 1 + bits};
}
constexpr CavlcRead ReadCavlcLevel(uint64_t window, uint32_t order) {
  auto zeros = static_cast<uint32_t>(std::countl_zero(window));
  if (zeros > kCavlcMostZeros) return {};
  return CavlcLevelAfter(window, zeros, order);
}

constexpr uint32_t CavlcLevelZeros(uint32_t level, uint32_t order) {
  if (level >= CavlcLongLevels(order)) {
    uint32_t rest = level - CavlcLongLevels(order) + 4096;
    return static_cast<uint32_t>(std::bit_width(rest)) + 2;
  }
  return order == 0 && level >= 14 ? 14 : level >> order;
}
constexpr CavlcCode CavlcLevelWith(uint32_t level, uint32_t zeros,
                                   uint32_t order) {
  uint32_t bits = CavlcLevelBits(zeros, order);
  uint32_t rest = level - CavlcLevelFrom(zeros, order);
  return {.bits = uint64_t{1} << bits | rest, .length = zeros + 1 + bits};
}
// Of a number up to CavlcMostLevel(order).
constexpr CavlcCode WriteCavlcLevel(uint32_t level, uint32_t order) {
  return CavlcLevelWith(level, CavlcLevelZeros(level, order), order);
}

// The other codes are in tables: the bits of each, and how many.
struct CavlcEntry {
  uint8_t bits = 0;
  uint8_t length = 0;
};

// How many coefficients a block has times 4, plus how many ones it ends with, at
// most 3 (table 9-5). What is expected of the block from its neighbours (nC) is
// 0 or 1, 2 or 3, and 4 to 7; the others are for the DC coefficients of chroma
// of 4:2:0 and of 4:2:2.
using CavlcTokens = std::array<CavlcEntry, size_t{17} * 4>;
inline constexpr std::array<CavlcTokens, 5> kCavlcTokens = {{
{{{1, 1}, {0, 0}, {0, 0}, {0, 0},
{5, 6}, {1, 2}, {0, 0}, {0, 0},
{7, 8}, {4, 6}, {1, 3}, {0, 0},
{7, 9}, {6, 8}, {5, 7}, {3, 5},
{7, 10}, {6, 9}, {5, 8}, {3, 6},
{7, 11}, {6, 10}, {5, 9}, {4, 7},
{15, 13}, {6, 11}, {5, 10}, {4, 8},
{11, 13}, {14, 13}, {5, 11}, {4, 9},
{8, 13}, {10, 13}, {13, 13}, {4, 10},
{15, 14}, {14, 14}, {9, 13}, {4, 11},
{11, 14}, {10, 14}, {13, 14}, {12, 13},
{15, 15}, {14, 15}, {9, 14}, {12, 14},
{11, 15}, {10, 15}, {13, 15}, {8, 14},
{15, 16}, {1, 15}, {9, 15}, {12, 15},
{11, 16}, {14, 16}, {13, 16}, {8, 15},
{7, 16}, {10, 16}, {9, 16}, {12, 16},
{4, 16}, {6, 16}, {5, 16}, {8, 16}}},
{{{3, 2}, {0, 0}, {0, 0}, {0, 0},
{11, 6}, {2, 2}, {0, 0}, {0, 0},
{7, 6}, {7, 5}, {3, 3}, {0, 0},
{7, 7}, {10, 6}, {9, 6}, {5, 4},
{7, 8}, {6, 6}, {5, 6}, {4, 4},
{4, 8}, {6, 7}, {5, 7}, {6, 5},
{7, 9}, {6, 8}, {5, 8}, {8, 6},
{15, 11}, {6, 9}, {5, 9}, {4, 6},
{11, 11}, {14, 11}, {13, 11}, {4, 7},
{15, 12}, {10, 11}, {9, 11}, {4, 9},
{11, 12}, {14, 12}, {13, 12}, {12, 11},
{8, 12}, {10, 12}, {9, 12}, {8, 11},
{15, 13}, {14, 13}, {13, 13}, {12, 12},
{11, 13}, {10, 13}, {9, 13}, {12, 13},
{7, 13}, {11, 14}, {6, 13}, {8, 13},
{9, 14}, {8, 14}, {10, 14}, {1, 13},
{7, 14}, {6, 14}, {5, 14}, {4, 14}}},
{{{15, 4}, {0, 0}, {0, 0}, {0, 0},
{15, 6}, {14, 4}, {0, 0}, {0, 0},
{11, 6}, {15, 5}, {13, 4}, {0, 0},
{8, 6}, {12, 5}, {14, 5}, {12, 4},
{15, 7}, {10, 5}, {11, 5}, {11, 4},
{11, 7}, {8, 5}, {9, 5}, {10, 4},
{9, 7}, {14, 6}, {13, 6}, {9, 4},
{8, 7}, {10, 6}, {9, 6}, {8, 4},
{15, 8}, {14, 7}, {13, 7}, {13, 5},
{11, 8}, {14, 8}, {10, 7}, {12, 6},
{15, 9}, {10, 8}, {13, 8}, {12, 7},
{11, 9}, {14, 9}, {9, 8}, {12, 8},
{8, 9}, {10, 9}, {13, 9}, {8, 8},
{13, 10}, {7, 9}, {9, 9}, {12, 9},
{9, 10}, {12, 10}, {11, 10}, {10, 10},
{5, 10}, {8, 10}, {7, 10}, {6, 10},
{1, 10}, {4, 10}, {3, 10}, {2, 10}}},
{{{1, 2}, {0, 0}, {0, 0}, {0, 0},
{7, 6}, {1, 1}, {0, 0}, {0, 0},
{4, 6}, {6, 6}, {1, 3}, {0, 0},
{3, 6}, {3, 7}, {2, 7}, {5, 6},
{2, 6}, {3, 8}, {2, 8}, {0, 7}}},
{{{1, 1}, {0, 0}, {0, 0}, {0, 0},
{15, 7}, {1, 2}, {0, 0}, {0, 0},
{14, 7}, {13, 7}, {1, 3}, {0, 0},
{7, 9}, {12, 7}, {11, 7}, {1, 5},
{6, 9}, {5, 9}, {10, 7}, {1, 6},
{7, 10}, {6, 10}, {4, 9}, {9, 7},
{7, 11}, {6, 11}, {5, 10}, {8, 7},
{7, 12}, {6, 12}, {5, 11}, {4, 10},
{7, 13}, {5, 12}, {4, 12}, {4, 11}}},
}};
inline constexpr uint32_t kCavlcChromaTokens = 3;

// How many zeros are before the last coefficient (tables 9-7 to 9-9), by how
// many coefficients there are, from 1 on: of any block but the DC coefficients
// of chroma, and of these for 4:2:0 and 4:2:2.
using CavlcZeros = std::array<std::array<CavlcEntry, 16>, 15>;
inline constexpr std::array<CavlcZeros, 3> kCavlcZeros = {{
{{{{{1, 1}, {3, 3}, {2, 3}, {3, 4}, {2, 4}, {3, 5}, {2, 5}, {3, 6}, {2, 6}, {3, 7}, {2, 7}, {3, 8}, {2, 8}, {3, 9}, {2, 9}, {1, 9}}},{{{7, 3}, {6, 3}, {5, 3}, {4, 3}, {3, 3}, {5, 4}, {4, 4}, {3, 4}, {2, 4}, {3, 5}, {2, 5}, {3, 6}, {2, 6}, {1, 6}, {0, 6}}},{{{5, 4}, {7, 3}, {6, 3}, {5, 3}, {4, 4}, {3, 4}, {4, 3}, {3, 3}, {2, 4}, {3, 5}, {2, 5}, {1, 6}, {1, 5}, {0, 6}}},{{{3, 5}, {7, 3}, {5, 4}, {4, 4}, {6, 3}, {5, 3}, {4, 3}, {3, 4}, {3, 3}, {2, 4}, {2, 5}, {1, 5}, {0, 5}}},{{{5, 4}, {4, 4}, {3, 4}, {7, 3}, {6, 3}, {5, 3}, {4, 3}, {3, 3}, {2, 4}, {1, 5}, {1, 4}, {0, 5}}},{{{1, 6}, {1, 5}, {7, 3}, {6, 3}, {5, 3}, {4, 3}, {3, 3}, {2, 3}, {1, 4}, {1, 3}, {0, 6}}},{{{1, 6}, {1, 5}, {5, 3}, {4, 3}, {3, 3}, {3, 2}, {2, 3}, {1, 4}, {1, 3}, {0, 6}}},{{{1, 6}, {1, 4}, {1, 5}, {3, 3}, {3, 2}, {2, 2}, {2, 3}, {1, 3}, {0, 6}}},{{{1, 6}, {0, 6}, {1, 4}, {3, 2}, {2, 2}, {1, 3}, {1, 2}, {1, 5}}},{{{1, 5}, {0, 5}, {1, 3}, {3, 2}, {2, 2}, {1, 2}, {1, 4}}},{{{0, 4}, {1, 4}, {1, 3}, {2, 3}, {1, 1}, {3, 3}}},{{{0, 4}, {1, 4}, {1, 2}, {1, 1}, {1, 3}}},{{{0, 3}, {1, 3}, {1, 1}, {1, 2}}},{{{0, 2}, {1, 2}, {1, 1}}},{{{0, 1}, {1, 1}}}}},
{{{{{1, 1}, {1, 2}, {1, 3}, {0, 3}}},{{{1, 1}, {1, 2}, {0, 2}}},{{{1, 1}, {0, 1}}}}},
{{{{{1, 1}, {2, 3}, {3, 3}, {2, 4}, {3, 4}, {1, 4}, {1, 5}, {0, 5}}},{{{0, 3}, {1, 2}, {1, 3}, {4, 3}, {5, 3}, {6, 3}, {7, 3}}},{{{0, 3}, {1, 3}, {1, 2}, {2, 2}, {6, 3}, {7, 3}}},{{{6, 3}, {0, 2}, {1, 2}, {2, 2}, {7, 3}}},{{{0, 2}, {1, 2}, {2, 2}, {3, 2}}},{{{0, 2}, {1, 2}, {1, 1}}},{{{0, 1}, {1, 1}}}}},
}};

// How many zeros are just before a coefficient (table 9-10), by how many are
// left, from 1 on; the last is for all above 6.
inline constexpr std::array<std::array<CavlcEntry, 15>, 7> kCavlcRuns = {{{{{1, 1}, {0, 1}}},{{{1, 1}, {1, 2}, {0, 2}}},{{{3, 2}, {2, 2}, {1, 2}, {0, 2}}},{{{3, 2}, {2, 2}, {1, 2}, {1, 3}, {0, 3}}},{{{3, 2}, {2, 2}, {3, 3}, {2, 3}, {1, 3}, {0, 3}}},{{{3, 2}, {0, 3}, {1, 3}, {3, 3}, {2, 3}, {5, 3}, {4, 3}}},{{{7, 3}, {6, 3}, {5, 3}, {4, 3}, {3, 3}, {2, 3}, {1, 3}, {1, 4}, {1, 5}, {1, 6}, {1, 7}, {1, 8}, {1, 9}, {1, 10}, {1, 11}}}}};

// Reads the codes of a table. After its zeros and a 1, a code has 3 bits at
// most, so these say which it is; one that is all zeros has fewer than 16.
class CavlcReader {
 public:
  constexpr CavlcReader() = default;
  constexpr explicit CavlcReader(std::span<const CavlcEntry> codes) {
    for (size_t i = 0; i < codes.size(); ++i) {
      uint32_t length = codes[i].length;
      if (length == 0) continue;
      auto bits = static_cast<uint32_t>(std::bit_width(codes[i].bits));
      uint32_t zeros = length - bits;
      // Of the 3 bits after the 1, those that are not of the code.
      uint32_t free = bits == 0 ? 0 : 4 - bits;
      size_t first = zeros * 8;
      if (bits > 0) first += (uint32_t{codes[i].bits} << free) % 8;
      size_t count = bits == 0 ? places_.size() - first : size_t{1} << free;
      for (size_t place = first; place < first + count; ++place) {
        places_[place] = {.bits = static_cast<uint8_t>(i),
                          .length = codes[i].length};
      }
    }
  }

  // Which of the codes comes next.
  constexpr CavlcRead Read(uint64_t window) const {
    // No code has more before a 1.
    auto zeros =
        std::min(static_cast<uint32_t>(std::countl_zero(window)), uint32_t{15});
    CavlcEntry found = places_[zeros * 8 + (window << (zeros + 1) >> 61)];
    return {.value = found.bits, .length = found.length};
  }

  // Whether each code is read where it stands, whatever comes after it, and
  // nothing else is.
  constexpr bool Reads(std::span<const CavlcEntry> codes) const {
    for (size_t i = 0; i < codes.size(); ++i) {
      CavlcEntry code = codes[i];
      if (code.length == 0) continue;
      if (code.length > 16 || (code.length == 16 && code.bits < 2)) return false;
      uint64_t least = uint64_t{code.bits} << (64 - code.length);
      for (uint64_t after : {uint64_t{0}, ~uint64_t{0} >> code.length}) {
        CavlcRead read = Read(least | after);
        if (read.value != i || read.length != code.length) return false;
      }
    }
    for (uint64_t zeros = 0; zeros < 16; ++zeros) {
      for (uint64_t after = 8; after < 16; ++after) {
        uint64_t window = after << 60 >> zeros;
        CavlcRead read = Read(window);
        if (read.length == 0) continue;
        if (window >> (64 - read.length) != codes[read.value].bits) return false;
      }
    }
    return true;
  }

 private:
  // By how many zeros come first, and by the 3 bits after the 1. The number of
  // the code is in `bits`.
  std::array<CavlcEntry, size_t{16} * 8> places_ = {};
};

}  // namespace refold

#endif  // REFOLD_H264_CAVLC_STEP_H_
