// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How Lytro's cameras write samples of 10 bits: 4 in 5 bytes, of which the
// first 4 have the upper bits of a sample each, and the last one the lower 2 of
// all, those of the first sample lowest. It is apart so that it can be proven
// (refold/core/proof/ten_bits_proof.cc).
#ifndef REFOLD_TEN_BITS_H_
#define REFOLD_TEN_BITS_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace refold {

inline constexpr size_t kTenBitSamples = 4;
inline constexpr size_t kTenBitBytes = 5;
inline constexpr uint16_t kMostTenBitSample = 1023;

using TenBitSamples = std::array<uint16_t, kTenBitSamples>;
using TenBitBytes = std::array<uint8_t, kTenBitBytes>;

constexpr TenBitSamples TenBitSamplesOf(const TenBitBytes &bytes) {
  uint32_t low = bytes[4];
  auto sample = [low](uint32_t high, uint32_t place) {
    return static_cast<uint16_t>(high << 2 | (low >> place & 3));
  };
  return {sample(bytes[0], 0), sample(bytes[1], 2), sample(bytes[2], 4),
          sample(bytes[3], 6)};
}

// Of samples that are no larger than kMostTenBitSample.
constexpr TenBitBytes TenBitBytesOf(const TenBitSamples &samples) {
  auto high = [](uint32_t sample) { return static_cast<uint8_t>(sample >> 2); };
  uint32_t low = (samples[0] & 3U) | (samples[1] & 3U) << 2 |
                 (samples[2] & 3U) << 4 | (samples[3] & 3U) << 6;
  return {high(samples[0]), high(samples[1]), high(samples[2]),
          high(samples[3]), static_cast<uint8_t>(low)};
}

}  // namespace refold

#endif  // REFOLD_TEN_BITS_H_
