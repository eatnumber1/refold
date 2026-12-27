// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How likely the decisions of a slice are at its start (ITU-T H.264, 9.3.1.1).
#ifndef REFOLD_H264_CONTEXTS_H_
#define REFOLD_H264_CONTEXTS_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "refold/h264_cabac.h"

namespace refold {

// Those after them are for 4:4:4 only.
inline constexpr size_t kH264Contexts = 460;
using H264Contexts = std::array<CabacContext, kH264Contexts>;

// `table` is H264SliceHeader::context_table, and `quantizer` that of the slice.
H264Contexts StartH264Contexts(uint32_t table, int32_t quantizer);

}  // namespace refold

#endif  // REFOLD_H264_CONTEXTS_H_
