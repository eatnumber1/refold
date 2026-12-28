// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps with which the scans of a JPEG picture send its numbers in parts
// (ITU-T T.81, annex G), as their writer and their reader take them. Each scan
// leaves some of the lowest bits of its numbers, `low`, to later ones.
// refold/core/proof/jpeg_part_step_proof.cc proves that a reader gets what a
// writer had.
#ifndef REFOLD_JPEG_PART_STEP_H_
#define REFOLD_JPEG_PART_STEP_H_

#include <bit>
#include <cstdint>
#include <cstdlib>

#include "refold/jpeg_blocks.h"

namespace refold {

// The most blocks that a run has.
inline constexpr uint32_t kMostJpegRun = 0x7FFF;

// What is sent of the first number of a block. In later scans it is the lowest
// bit of this.
inline int32_t JpegFirstPart(int16_t value, uint32_t low) {
  return value >> low;
}

// What is sent of any other, without its sign. If it was not 0 in the scan
// before, it is the lowest bit of this.
inline uint32_t JpegOtherPart(int16_t value, uint32_t low) {
  return static_cast<uint32_t>(std::abs(value)) >> low;
}

// Sets a number of which this is the first part, with its sign. It fits 16
// bits, and `low` is less than 16. False if it is too large.
inline bool SetJpegNumber(int32_t part, uint32_t low, int16_t &number) {
  int32_t value = part * (1 << low);
  if (std::abs(value) >= kJpegLimit) return false;
  number = static_cast<int16_t>(value);
  return true;
}

// Adds the next bit to the first number of a block. False if it is too large
// then.
inline bool RefineJpegFirst(uint32_t bit, uint32_t low, int16_t &number) {
  number = static_cast<int16_t>(number | static_cast<int32_t>(bit << low));
  return std::abs(number) < kJpegLimit;
}

// Adds the next bit to any other that is not 0. False if it is too large then.
inline bool RefineJpegOther(uint32_t bit, uint32_t low, int16_t &number) {
  int32_t more = static_cast<int32_t>(bit << low);
  if (std::abs(number) + more >= kJpegLimit) return false;
  number = static_cast<int16_t>(number < 0 ? number - more : number + more);
  return true;
}

// How the length of a run is written.
struct JpegRunLength {
  // So many bits follow the code, which has their number, and they are `more`.
  uint32_t bits = 0;
  uint32_t more = 0;

  uint32_t length() const { return (1U << bits) + more; }
};

// Of a run of at least one block.
inline JpegRunLength JpegRunLengthOf(uint32_t length) {
  auto bits = static_cast<uint32_t>(std::bit_width(length)) - 1;
  return {.bits = bits, .more = length - (1U << bits)};
}

}  // namespace refold

#endif  // REFOLD_JPEG_PART_STEP_H_
