// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The numbers of a JPEG picture that its scan codes (ITU-T T.81), without how
// they are coded there. refold/jpeg_scan.h reads and writes them, and
// refold/jpeg_model.h stores them in less.
#ifndef REFOLD_JPEG_BLOCKS_H_
#define REFOLD_JPEG_BLOCKS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace refold {

inline constexpr size_t kJpegBlockSide = 8;
inline constexpr size_t kJpegBlock = kJpegBlockSide * kJpegBlockSide;
inline constexpr size_t kMostJpegComponents = 4;
// A number of a block that is so large, or its negative, is in no picture of 8
// bits.
inline constexpr int32_t kJpegLimit = 4096;

// Eight rows of eight, the horizontal frequencies in each row.
using JpegBlock = std::array<int16_t, kJpegBlock>;

// The places of a block in the order in which a scan has them.
inline constexpr std::array<uint8_t, kJpegBlock> kJpegZigzag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// The last in that order that is not 0, and 0 if none after the first is so.
inline size_t LastJpegNumber(const JpegBlock &block) {
  size_t last = kJpegBlock - 1;
  while (last > 0 && block[kJpegZigzag[last]] == 0) --last;
  return last;
}
// Sets those from `z` on to 0, in that order.
inline void EndJpegBlock(JpegBlock &block, size_t z) {
  for (; z < kJpegBlock; ++z) block[kJpegZigzag[z]] = 0;
}

struct JpegComponent {
  // How many blocks an MCU has of it, each 1 to 4.
  uint32_t across = 1;
  uint32_t down = 1;
  // As in a JpegBlock.
  std::array<uint16_t, kJpegBlock> quantizers = {};
};

struct JpegLayout {
  uint32_t mcus_across = 0;
  uint32_t mcu_rows = 0;
  // One to kMostJpegComponents. The first is the brightness, where there are
  // several.
  std::vector<JpegComponent> components;

  uint32_t BlocksAcross(size_t component) const {
    return mcus_across * components[component].across;
  }
  // Of all components.
  uint32_t BlocksInMcu() const {
    uint32_t blocks = 0;
    for (const JpegComponent &component : components) {
      blocks += component.across * component.down;
    }
    return blocks;
  }
};

// The blocks of one row of MCUs: of each component, `down` rows one after the
// other.
struct JpegMcuRow {
  explicit JpegMcuRow(const JpegLayout &layout) {
    for (size_t i = 0; i < layout.components.size(); ++i) {
      blocks.emplace_back(size_t{layout.BlocksAcross(i)} *
                          layout.components[i].down);
    }
  }

  const JpegBlock &At(const JpegLayout &layout, size_t component,
                      uint32_t across, uint32_t down) const {
    return blocks[component]
                 [size_t{down} * layout.BlocksAcross(component) + across];
  }
  JpegBlock &At(const JpegLayout &layout, size_t component, uint32_t across,
                uint32_t down) {
    return blocks[component]
                 [size_t{down} * layout.BlocksAcross(component) + across];
  }

  // How many numbers a model codes: of each block those up to the last that is
  // not 0, and the first in any case.
  uint64_t Numbers() const {
    uint64_t numbers = 0;
    for (const std::vector<JpegBlock> &component : blocks) {
      for (const JpegBlock &block : component) {
        numbers += LastJpegNumber(block) + 1;
      }
    }
    return numbers;
  }

  std::vector<std::vector<JpegBlock>> blocks;
};

}  // namespace refold

#endif  // REFOLD_JPEG_BLOCKS_H_
