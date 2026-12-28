// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Zeros behind a NAL unit of H.264 or H.265 that are no part of it. Some
// hardware encoders give each parameter set of an MP4 or MKV file a fixed size
// and fill it up with them. No unit ends with a zero (ITU-T H.264, 7.4.1). It
// is apart so that it can be proven (refold/core/proof/nal_padding_proof.cc).
#ifndef REFOLD_NAL_PADDING_H_
#define REFOLD_NAL_PADDING_H_

#include <cstdint>
#include <span>

namespace refold {

// `unit` without them. Its first byte, which says what it is, stays.
constexpr std::span<const uint8_t> WithoutPadding(
    std::span<const uint8_t> unit) {
  while (unit.size() > 1 && unit.back() == 0) {
    unit = unit.first(unit.size() - 1);
  }
  return unit;
}

}  // namespace refold

#endif  // REFOLD_NAL_PADDING_H_
