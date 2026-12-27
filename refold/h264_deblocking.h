// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Smooths the edges of a picture's blocks, once all of it is there (ITU-T
// H.264, 8.7). Later pictures are predicted from what this leaves.
#ifndef REFOLD_H264_DEBLOCKING_H_
#define REFOLD_H264_DEBLOCKING_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/h264_frame.h"

namespace refold {

// What it needs to know of a macroblock beside its motion.
struct H264Edges {
  // Its slice, by a number that is not 0. 0 is for one that is not there.
  uint32_t slice = 0;
  bool is_intra = false;
  bool has_8x8 = false;
  // The 4x4 blocks of luma, in rows, that have coefficients or are part of an
  // 8x8 block with any.
  uint16_t has_coefficients = 0;
  // Of luma, without what more bits add to it.
  int32_t quantizer = 0;
  // Of its slice: disable_deblocking_filter_idc, twice slice_alpha_c0_offset
  // and slice_beta_offset, and the offsets of the chroma planes' quantizers.
  uint32_t mode = 0;
  std::array<int32_t, 2> offsets = {0, 0};
  std::array<int32_t, 2> chroma_quantizers = {0, 0};
};

// `macroblocks` are those of the whole picture.
void DeblockH264(std::span<const H264Edges> macroblocks, uint32_t luma_bits,
                 uint32_t chroma_bits, H264Frame &frame);

}  // namespace refold

#endif  // REFOLD_H264_DEBLOCKING_H_
