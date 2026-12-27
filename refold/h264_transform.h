// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// From the coefficients of H.264's blocks to samples (ITU-T H.264, 8.5).
//
// Coefficients may be anything that the walk lets through: those that are more
// than a stream may have are cut, so that nothing overflows.
#ifndef REFOLD_H264_TRANSFORM_H_
#define REFOLD_H264_TRANSFORM_H_

#include <array>
#include <cstdint>
#include <span>

#include "refold/h264_headers.h"
#include "refold/h264_prediction.h"

namespace refold {

// The scanning order of a frame (table 8-2): column + size * row.
inline constexpr std::array<uint8_t, 16> kH264Zigzag4x4 = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
inline constexpr std::array<uint8_t, 64> kH264Zigzag8x8 = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// How much each coefficient counts, by kind of block as in H264Scaling, by the
// remainder of the quantizer by 6 and by its place in rows (LevelScale).
struct H264Scales {
  std::array<std::array<std::array<int32_t, 16>, 6>, 6> small = {};
  std::array<std::array<std::array<int32_t, 64>, 6>, 2> large = {};
};
H264Scales MakeH264Scales(const H264Sequence &sequence,
                          const H264Parameters &parameters);

// The quantizer of a chroma plane for that of luma, both without what more bits
// add to them (table 8-15).
int32_t H264ChromaQuantizer(int32_t luma, int32_t offset, uint32_t bits);

// A quantizer here is at least 0: it has what more bits add to it.

// The DC coefficients of a whole intra macroblock's luma, in scanning order.
// Gives those of its 4x4 blocks in rows, ready for the transform.
std::array<int32_t, 16> TransformH264LumaDc(std::span<const int32_t, 16> values,
                                            const H264Scales &scales,
                                            int32_t quantizer);
// Those of a chroma plane: 4 of 4:2:0, or 8 of 4:2:2, as they are coded. `kind`
// is that of its 4x4 blocks. Gives those of its blocks in rows.
std::array<int32_t, 8> TransformH264ChromaDc(std::span<const int32_t> values,
                                             const H264Scales &scales,
                                             size_t kind, int32_t quantizer);

// These add a block to what is in its place. `dc`, if there is one, is used
// instead of the first value.
void AddH264Block4x4(std::span<const int32_t, 16> values,
                     std::optional<int32_t> dc, const H264Scales &scales,
                     size_t kind, int32_t quantizer, uint32_t bits,
                     const H264Area &block);
void AddH264Block8x8(std::span<const int32_t, 64> values,
                     const H264Scales &scales, size_t kind, int32_t quantizer,
                     uint32_t bits, const H264Area &block);

}  // namespace refold

#endif  // REFOLD_H264_TRANSFORM_H_
