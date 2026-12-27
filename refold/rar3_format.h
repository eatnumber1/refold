// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The numbers of the format that the versions 2.9 to 4 of RAR pack to, for the
// decoder (rar3_decoder.h) and for what writes it again (rar3_writer.h).
#ifndef REFOLD_RAR3_FORMAT_H_
#define REFOLD_RAR3_FORMAT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

// The farthest that a distance reaches.
inline constexpr uint32_t kRar3Window = uint32_t{4} << 20;

// The four prefix codes of a block, whose lengths stand one after another, and
// the code that those are written with.
inline constexpr size_t kRar3MainSymbols = 299;
inline constexpr size_t kRar3DistanceSymbols = 60;
inline constexpr size_t kRar3LowDistanceSymbols = 17;
inline constexpr size_t kRar3LengthSymbols = 28;
inline constexpr size_t kRar3AllSymbols =
    kRar3MainSymbols + kRar3DistanceSymbols + kRar3LowDistanceSymbols +
    kRar3LengthSymbols;
inline constexpr size_t kRar3CodeLengthSymbols = 20;
inline constexpr size_t kRar3LongestCode = 15;
using Rar3Lengths = std::array<uint8_t, kRar3AllSymbols>;

// Symbols of the main code behind the 256 bytes, each the first of its kind.
inline constexpr uint32_t kRar3EndSymbol = 256;
inline constexpr uint32_t kRar3FilterSymbol = 257;
inline constexpr uint32_t kRar3RepeatSymbol = 258;
inline constexpr uint32_t kRar3OldDistanceSymbol = 259;
inline constexpr uint32_t kRar3ShortSymbol = 263;
inline constexpr uint32_t kRar3MatchSymbol = 271;
// Of the code for the low bits of a distance: they are the last ones again, for
// this distance and the 15 after it.
inline constexpr uint32_t kRar3SameLowSymbol = 16;
inline constexpr int kRar3SameLowRepeats = 15;
inline constexpr uint32_t kRar3LowBits = 4;

// Lengths of a match before what its distance adds.
inline constexpr uint32_t kRar3OldLength = 2;
inline constexpr uint32_t kRar3MatchLength = 3;
// How much longer a match is because it is so far away.
constexpr uint32_t Rar3FarLength(uint32_t distance) {
  return (distance >= 0x2000 ? 1U : 0U) + (distance >= 0x40000 ? 1U : 0U);
}

// A symbol's smallest value and how many bits are added to it.
struct Rar3Base {
  uint32_t value = 0;
  uint32_t bits = 0;
};

// Each value begins where the one before it ends.
template <size_t kSize>
constexpr std::array<Rar3Base, kSize> Rar3Bases(
    std::array<uint8_t, kSize> bits) {
  std::array<Rar3Base, kSize> bases;
  uint32_t value = 0;
  for (size_t i = 0; i < kSize; ++i) {
    bases[i] = {.value = value, .bits = bits[i]};
    value += 1U << bits[i];
  }
  return bases;
}

inline constexpr auto kRar3LengthBases =
    Rar3Bases(std::array<uint8_t, kRar3LengthSymbols>{
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2,
        2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5});
inline constexpr auto kRar3DistanceBases =
    Rar3Bases(std::array<uint8_t, kRar3DistanceSymbols>{
        0,  0,  0,  0,  1,  1,  2,  2,  3,  3,  4,  4,  5,  5,  6,
        6,  7,  7,  8,  8,  9,  9,  10, 10, 11, 11, 12, 12, 13, 13,
        14, 14, 15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
        16, 16, 16, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18});
// Of the symbols from kRar3ShortSymbol on, whose length is 2.
inline constexpr auto kRar3ShortBases =
    Rar3Bases(std::array<uint8_t, 8>{2, 2, 3, 4, 5, 6, 6, 6});
inline constexpr uint32_t kRar3ShortLength = 2;
inline constexpr uint32_t kRar3ShortDistances = 256;
static_assert(kRar3DistanceBases.back().value + (1U << 18) == kRar3Window);
static_assert(kRar3LengthBases.back().value == 224);
static_assert(kRar3ShortBases.back().value + (1U << 6) == kRar3ShortDistances);

// The longest match of the symbols from kRar3OldDistanceSymbol on.
inline constexpr uint32_t kRar3LengthValues =
    kRar3LengthBases.back().value + (1U << kRar3LengthBases.back().bits);

// The symbol that `value` belongs to. The last one if it is beyond them all.
template <size_t kSize>
constexpr uint32_t Rar3SymbolOf(const std::array<Rar3Base, kSize> &bases,
                                uint32_t value) {
  uint32_t first = 0;
  uint32_t last = kSize - 1;
  while (first < last) {
    uint32_t middle = (first + last + 1) / 2;
    if (bases[middle].value <= value) {
      first = middle;
    } else {
      last = middle - 1;
    }
  }
  return first;
}

// The byte behind an escape in PPMd: what comes next.
inline constexpr uint8_t kRar3PpmdNewBlock = 0;
// The escape itself, as a byte of the file.
inline constexpr uint8_t kRar3PpmdEscape = 1;
inline constexpr uint8_t kRar3PpmdEndOfFile = 2;
inline constexpr uint8_t kRar3PpmdFilter = 3;
inline constexpr uint8_t kRar3PpmdCopy = 4;
inline constexpr uint8_t kRar3PpmdRun = 5;
inline constexpr uint32_t kRar3PpmdCopyDistance = 2;
inline constexpr uint32_t kRar3PpmdCopyLength = 32;
inline constexpr uint32_t kRar3PpmdRunLength = 4;
// The flags of a block's first byte, whose highest bit says that it is PPMd.
inline constexpr uint32_t kRar3PpmdNewModel = 0x20;
inline constexpr uint32_t kRar3PpmdNewEscape = 0x40;
inline constexpr uint32_t kRar3PpmdOrder = 0x1F;

// The order that the flags of a new model say.
constexpr uint32_t Rar3PpmdOrderOf(uint32_t flags) {
  uint32_t order = (flags & kRar3PpmdOrder) + 1;
  return order > 16 ? 16 + (order - 16) * 3 : order;
}

}  // namespace refold

#endif  // REFOLD_RAR3_FORMAT_H_
