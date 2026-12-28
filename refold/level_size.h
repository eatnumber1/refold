// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The size of a coefficient, split into a step, which is foreseen, and bits,
// which hardly can be. The steps 0 to 3 are the sizes 1 to 4, and from there on
// two steps double it. Proven to give each size back (level_size_proof.cc in
// refold/core/proof). Stored data depends on it.
#ifndef REFOLD_LEVEL_SIZE_H_
#define REFOLD_LEVEL_SIZE_H_

#include <bit>
#include <cstdint>

namespace refold {

struct LevelSize {
  // The steps without bits.
  static constexpr uint32_t kExact = 4;
  // That of the largest sizes. No format has them.
  static constexpr uint32_t kMostStep = 51;

  static constexpr uint32_t kMostSize = 1U << 26;

  uint32_t step = 0;
  uint32_t rest = 0;
};

// How many bits `rest` has. The step is kMostStep at most.
constexpr uint32_t LevelSizeBits(uint32_t step) {
  return step < LevelSize::kExact ? 0 : step / 2 - 1;
}

// Of a size from 1 to kMostSize.
constexpr LevelSize LevelSizeOf(uint32_t size) {
  uint32_t less = size - 1;
  if (less < LevelSize::kExact) return {.step = less, .rest = 0};
  auto bits = static_cast<uint32_t>(std::bit_width(less)) - 2;
  return {.step = 2 * bits + (less >> bits),
          .rest = less & ((uint32_t{1} << bits) - 1)};
}

constexpr uint32_t LevelOf(LevelSize size) {
  if (size.step < LevelSize::kExact) return size.step + 1;
  return ((2 + size.step % 2) << LevelSizeBits(size.step) | size.rest) + 1;
}

}  // namespace refold

#endif  // REFOLD_LEVEL_SIZE_H_
