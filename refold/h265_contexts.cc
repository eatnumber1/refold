// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_contexts.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/h264_cabac.h"

namespace refold {
namespace {

// initValue of tables 9-5 to 9-37, for each of the three values of initType,
// which 9.3.2.2 says how to choose. An element that a kind of slice does not
// have has 154 there. The numbers were taken from Kvazaar
// (third_party/kvazaar/README.md).
constexpr std::array<std::array<uint8_t, 3>, kH265Contexts> kStarts = {{
    // sao_merge_left_flag and sao_merge_up_flag
    {153, 153, 153},
    // sao_type_idx_luma and sao_type_idx_chroma
    {200, 185, 160},
    // split_cu_flag
    {139, 107, 107},
    {141, 139, 139},
    {157, 126, 126},
    // cu_transquant_bypass_flag
    {154, 154, 154},
    // cu_skip_flag
    {154, 197, 197},
    {154, 185, 185},
    {154, 201, 201},
    // pred_mode_flag
    {154, 149, 134},
    // part_mode
    {184, 154, 154},
    {154, 139, 139},
    {154, 154, 154},
    {154, 154, 154},
    // prev_intra_luma_pred_flag
    {184, 154, 183},
    // intra_chroma_pred_mode
    {63, 152, 152},
    // rqt_root_cbf
    {154, 79, 79},
    // merge_flag
    {154, 110, 154},
    // merge_idx
    {154, 122, 137},
    // inter_pred_idc
    {154, 95, 95},
    {154, 79, 79},
    {154, 63, 63},
    {154, 31, 31},
    {154, 31, 31},
    // ref_idx_l0 and ref_idx_l1
    {154, 153, 153},
    {154, 153, 153},
    // mvp_l0_flag and mvp_l1_flag
    {154, 168, 168},
    // split_transform_flag
    {153, 124, 224},
    {138, 138, 167},
    {138, 94, 122},
    // cbf_luma
    {111, 153, 153},
    {141, 111, 111},
    // cbf_cb and cbf_cr
    {94, 149, 149},
    {138, 107, 92},
    {182, 167, 167},
    {154, 154, 154},
    {154, 154, 154},
    // abs_mvd_greater0_flag and abs_mvd_greater1_flag
    {154, 140, 169},
    {154, 198, 198},
    // cu_qp_delta_abs
    {154, 154, 154},
    {154, 154, 154},
    // transform_skip_flag
    {139, 139, 139},
    {139, 139, 139},
    // last_sig_coeff_x_prefix
    {110, 125, 125},
    {110, 110, 110},
    {124, 94, 124},
    {125, 110, 110},
    {140, 95, 95},
    {153, 79, 94},
    {125, 125, 125},
    {127, 111, 111},
    {140, 110, 111},
    {109, 78, 79},
    {111, 110, 125},
    {143, 111, 126},
    {127, 111, 111},
    {111, 95, 111},
    {79, 94, 79},
    {108, 108, 108},
    {123, 123, 123},
    {63, 108, 93},
    // last_sig_coeff_y_prefix
    {110, 125, 125},
    {110, 110, 110},
    {124, 94, 124},
    {125, 110, 110},
    {140, 95, 95},
    {153, 79, 94},
    {125, 125, 125},
    {127, 111, 111},
    {140, 110, 111},
    {109, 78, 79},
    {111, 110, 125},
    {143, 111, 126},
    {127, 111, 111},
    {111, 95, 111},
    {79, 94, 79},
    {108, 108, 108},
    {123, 123, 123},
    {63, 108, 93},
    // coded_sub_block_flag
    {91, 121, 121},
    {171, 140, 140},
    {134, 61, 61},
    {141, 154, 154},
    // sig_coeff_flag
    {111, 155, 170},
    {111, 154, 154},
    {125, 139, 139},
    {110, 153, 153},
    {110, 139, 139},
    {94, 123, 123},
    {124, 123, 123},
    {108, 63, 63},
    {124, 153, 124},
    {107, 166, 166},
    {125, 183, 183},
    {141, 140, 140},
    {179, 136, 136},
    {153, 153, 153},
    {125, 154, 154},
    {107, 166, 166},
    {125, 183, 183},
    {141, 140, 140},
    {179, 136, 136},
    {153, 153, 153},
    {125, 154, 154},
    {107, 166, 166},
    {125, 183, 183},
    {141, 140, 140},
    {179, 136, 136},
    {153, 153, 153},
    {125, 154, 154},
    {140, 170, 170},
    {139, 153, 153},
    {182, 123, 138},
    {182, 123, 138},
    {152, 107, 122},
    {136, 121, 121},
    {152, 107, 122},
    {136, 121, 121},
    {153, 167, 167},
    {136, 151, 151},
    {139, 183, 183},
    {111, 140, 140},
    {136, 151, 151},
    {139, 183, 183},
    {111, 140, 140},
    // coeff_abs_level_greater1_flag
    {140, 154, 154},
    {92, 196, 196},
    {137, 196, 167},
    {138, 167, 167},
    {140, 154, 154},
    {152, 152, 152},
    {138, 167, 167},
    {139, 182, 182},
    {153, 182, 182},
    {74, 134, 134},
    {149, 149, 149},
    {92, 136, 136},
    {139, 153, 153},
    {107, 121, 121},
    {122, 136, 136},
    {152, 137, 122},
    {140, 169, 169},
    {179, 194, 208},
    {166, 166, 166},
    {182, 167, 167},
    {140, 154, 154},
    {227, 167, 152},
    {122, 137, 167},
    {197, 182, 182},
    // coeff_abs_level_greater2_flag
    {138, 107, 107},
    {153, 167, 167},
    {136, 91, 91},
    {167, 122, 107},
    {152, 107, 107},
    {152, 167, 167},
    // cu_chroma_qp_offset_flag
    {154, 154, 154},
    // cu_chroma_qp_offset_idx
    {154, 154, 154},
}};

}  // namespace

H265Contexts StartH265Contexts(uint32_t table, int32_t quantizer) {
  H265Contexts contexts;
  quantizer = std::clamp(quantizer, 0, 51);
  for (size_t i = 0; i < contexts.size(); ++i) {
    int32_t start = kStarts[i][table];
    int32_t slope = (start >> 4) * 5 - 45;
    int32_t offset = ((start & 15) << 3) - 16;
    int32_t state = std::clamp(((slope * quantizer) >> 4) + offset, 1, 126);
    contexts[i] = static_cast<CabacContext>(state < 64 ? (63 - state) * 2
                                                       : (state - 64) * 2 + 1);
  }
  return contexts;
}

}  // namespace refold
