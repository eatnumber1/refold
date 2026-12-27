// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What H.264 foresees of the samples of a block: from those around it (ITU-T
// H.264, 8.3), or from another picture (8.4.2).
#ifndef REFOLD_H264_PREDICTION_H_
#define REFOLD_H264_PREDICTION_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/h264_frame.h"

namespace refold {

// A part of rows of samples that are `stride` apart.
struct H264Area {
  // All of them, also those around the area.
  std::span<uint16_t> samples;
  // The first one of the area.
  size_t start = 0;
  size_t stride = 0;
  uint32_t width = 0;
  uint32_t height = 0;

  uint16_t &At(int32_t x, int32_t y) const {
    ptrdiff_t from = ptrdiff_t{y} * static_cast<ptrdiff_t>(stride) + x;
    return samples[start + static_cast<size_t>(from)];
  }
  std::span<uint16_t> Row(size_t y) const {
    return samples.subspan(start + y * stride, width);
  }
};

// Which samples around a block may be used.
struct H264Around {
  bool left = false;
  bool above = false;
  bool corner = false;
  // Above and to the right of it.
  bool right = false;
};

// The modes of an intra 4x4 or 8x8 block (tables 8-2 and 8-3).
enum class H264Mode : uint8_t {
  kVertical,
  kHorizontal,
  kMean,
  kDownLeft,
  kDownRight,
  kVerticalRight,
  kHorizontalDown,
  kVerticalLeft,
  kHorizontalUp,
};
// Those of a whole macroblock's luma (table 8-4). Chroma numbers the same
// ones differently (table 8-5).
enum class H264WholeMode : uint8_t { kVertical, kHorizontal, kMean, kPlane };

// These write a block from the samples around it, which stand in the same
// plane. Samples have `bits` bits. A mode that needs samples that may not be
// used, which no stream should have, takes 0 for them.

// `block` is 4x4 or 8x8.
void PredictH264Block(H264Mode mode, const H264Around &around, uint32_t bits,
                      const H264Area &block);
// `block` is 16x16.
void PredictH264Luma(H264WholeMode mode, const H264Around &around,
                     uint32_t bits, const H264Area &block);
// `block` is 8x8 or 8x16.
void PredictH264Chroma(H264WholeMode mode, const H264Around &around,
                       uint32_t bits, const H264Area &block);

// These write what stands at (x, y) of a plane, which may be outside of it.
// The block is at most 16x16. The planes are not empty.

// x and y are in quarters.
void SampleH264Luma(const H264Plane &plane, int32_t x, int32_t y, uint32_t bits,
                    const H264Area &block);
// x and y are in eighths.
void SampleH264Chroma(const H264Plane &plane, int32_t x, int32_t y,
                      const H264Area &block);

// How two predictions become one, or one another (8.4.2.3).
struct H264Weighing {
  std::array<int32_t, 2> weights = {1, 1};
  std::array<int32_t, 2> offsets = {0, 0};
  // At most 7.
  uint32_t shift = 0;
};
// Of `from`, whose rows have the stride of `block`. Each weight is from -128 to
// 128 and each offset from -32768 to 32767.
void WeighH264(std::span<const uint16_t> from, int32_t weight, int32_t offset,
               uint32_t shift, uint32_t bits, const H264Area &block);
void WeighH264(std::span<const uint16_t> first,
               std::span<const uint16_t> second, const H264Weighing &weighing,
               uint32_t bits, const H264Area &block);

}  // namespace refold

#endif  // REFOLD_H264_PREDICTION_H_
