// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A picture of an H.264 stream, with what later pictures need to know of it.
#ifndef REFOLD_H264_FRAME_H_
#define REFOLD_H264_FRAME_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace refold {

// Rows of samples, whatever number of bits they have.
struct H264Plane {
  size_t width = 0;
  size_t height = 0;
  std::vector<uint16_t> samples;
};

// In quarters of a luma sample.
struct H264Vector {
  int16_t x = 0;
  int16_t y = 0;
  bool operator==(const H264Vector &) const = default;
};

// The motion of a 4x4 block, by list.
struct H264Motion {
  std::array<H264Vector, 2> vectors = {};
  // -1 for none. Both are none in intra.
  std::array<int8_t, 2> references = {-1, -1};
  // The numbers of the pictures that these are. 0 for none.
  std::array<uint64_t, 2> pictures = {0, 0};
  // Their orders.
  std::array<int32_t, 2> orders = {0, 0};

  bool operator==(const H264Motion &) const = default;
};

struct H264Frame {
  // Every picture has another.
  uint64_t number = 0;
  // PicOrderCnt: they are shown in this order.
  int32_t order = 0;
  // How many IDR pictures there were up to this one. Those of a later one are
  // shown later.
  uint64_t period = 0;
  // Luma and, unless it is grey, chroma.
  std::array<H264Plane, 3> planes;
  // By 4x4 block, in rows of the whole picture.
  size_t blocks_in_row = 0;
  std::vector<H264Motion> motion;
};

}  // namespace refold

#endif  // REFOLD_H264_FRAME_H_
