// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How lossless JPEG (ITU-T T.81, annex H) writes how far a sample is from the
// one that was foreseen. It is apart so that it can be proven
// (refold/core/proof/lossless_jpeg_step_proof.cc).
#ifndef REFOLD_LOSSLESS_JPEG_STEP_H_
#define REFOLD_LOSSLESS_JPEG_STEP_H_

#include <bit>
#include <cstdint>

namespace refold {

inline constexpr uint32_t kMostJpegBits = 16;

// The number of bits is written with a Huffman code, and the bits follow. If
// there are 16, which is for a distance of 32,768 alone, none follow.
struct JpegDistance {
  uint32_t bits = 0;
  uint32_t value = 0;

  constexpr uint32_t bits_that_follow() const {
    return bits == kMostJpegBits ? 0 : bits;
  }
};

// Distances are taken modulo 65,536, from -32,767 to 32,768. One that is less
// than 0 is written as the bits of the number before it.
constexpr JpegDistance JpegDistanceOf(uint16_t sample, uint16_t foreseen) {
  uint32_t up = (uint32_t{sample} - uint32_t{foreseen}) & 0xFFFF;
  bool is_less = up > 0x8000;
  uint32_t size = is_less ? 0x10000 - up : up;
  auto bits = static_cast<uint32_t>(std::bit_width(size));
  if (bits == kMostJpegBits) return {.bits = bits, .value = 0};
  return {.bits = bits, .value = is_less ? (1U << bits) - 1 - size : size};
}

// Of a distance with no more than 16 bits, and a value of no more bits.
constexpr uint16_t JpegSampleAt(const JpegDistance &distance,
                                uint16_t foreseen) {
  if (distance.bits == 0) return foreseen;
  if (distance.bits == kMostJpegBits) {
    return static_cast<uint16_t>(foreseen + 0x8000U);
  }
  bool is_less = (distance.value >> (distance.bits - 1)) == 0;
  uint32_t up = is_less ? distance.value + 0x10001 - (1U << distance.bits)
                        : distance.value;
  return static_cast<uint16_t>(foreseen + up);
}

}  // namespace refold

#endif  // REFOLD_LOSSLESS_JPEG_STEP_H_
