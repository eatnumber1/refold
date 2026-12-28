// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How likely the decisions of an H.265 slice are at its start (ITU-T H.265,
// 9.3.2.2). The coder itself is that of H.264 (refold/h264_cabac.h).
#ifndef REFOLD_H265_CONTEXTS_H_
#define REFOLD_H265_CONTEXTS_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/h264_cabac.h"

namespace refold {

// Where the contexts of each element begin.
enum H265Context : uint32_t {
  // sao_merge_left_flag and sao_merge_up_flag
  kH265MergeOffsets = 0,
  // sao_type_idx_luma and sao_type_idx_chroma
  kH265OffsetType = kH265MergeOffsets + 1,
  // split_cu_flag
  kH265Split = kH265OffsetType + 1,
  // cu_transquant_bypass_flag
  kH265Lossless = kH265Split + 3,
  // cu_skip_flag
  kH265Skipped = kH265Lossless + 1,
  // pred_mode_flag
  kH265Intra = kH265Skipped + 3,
  // part_mode
  kH265Shape = kH265Intra + 1,
  // prev_intra_luma_pred_flag
  kH265Foreseen = kH265Shape + 4,
  // intra_chroma_pred_mode
  kH265ChromaMode = kH265Foreseen + 1,
  // rqt_root_cbf
  kH265Residual = kH265ChromaMode + 1,
  // merge_flag
  kH265Merges = kH265Residual + 1,
  // merge_idx
  kH265Candidate = kH265Merges + 1,
  // inter_pred_idc
  kH265Lists = kH265Candidate + 1,
  // ref_idx_l0 and ref_idx_l1
  kH265Reference = kH265Lists + 5,
  // mvp_l0_flag and mvp_l1_flag
  kH265Predictor = kH265Reference + 2,
  // split_transform_flag
  kH265SplitTransform = kH265Predictor + 1,
  // cbf_luma
  kH265HasLuma = kH265SplitTransform + 3,
  // cbf_cb and cbf_cr
  kH265HasChroma = kH265HasLuma + 2,
  // abs_mvd_greater0_flag and abs_mvd_greater1_flag
  kH265Motion = kH265HasChroma + 5,
  // cu_qp_delta_abs
  kH265Quantizer = kH265Motion + 2,
  // transform_skip_flag
  kH265SkipsTransform = kH265Quantizer + 2,
  // last_sig_coeff_x_prefix
  kH265LastColumn = kH265SkipsTransform + 2,
  // last_sig_coeff_y_prefix
  kH265LastRow = kH265LastColumn + 18,
  // coded_sub_block_flag
  kH265HasSquare = kH265LastRow + 18,
  // sig_coeff_flag
  kH265Significant = kH265HasSquare + 4,
  // coeff_abs_level_greater1_flag
  kH265OverOne = kH265Significant + 42,
  // coeff_abs_level_greater2_flag
  kH265OverTwo = kH265OverOne + 24,
  // cu_chroma_qp_offset_flag
  kH265ChromaQuantizer = kH265OverTwo + 6,
  // cu_chroma_qp_offset_idx
  kH265ChromaQuantizerNumber = kH265ChromaQuantizer + 1,
  kH265Contexts = kH265ChromaQuantizerNumber + 1,
};
using H265Contexts = std::array<CabacContext, kH265Contexts>;

// `table` is H265SliceHeader::context_table, and `quantizer` that of the slice.
H265Contexts StartH265Contexts(uint32_t table, int32_t quantizer);

}  // namespace refold

#endif  // REFOLD_H265_CONTEXTS_H_
