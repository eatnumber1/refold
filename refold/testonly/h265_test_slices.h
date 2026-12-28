// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The slices of an H.265 stream for tests.
#ifndef REFOLD_TESTONLY_H265_TEST_SLICES_H_
#define REFOLD_TESTONLY_H265_TEST_SLICES_H_

#include <cstdint>
#include <span>
#include <vector>

#include "refold/h265_headers.h"

namespace refold {

struct H265TestSlice {
  H265ParameterSets::Slice slice;
  H265UnitHeader unit;
  std::vector<uint8_t> payload;

  std::span<const uint8_t> data() const {
    return std::span(payload).subspan(slice.header.data);
  }
};

// A header that cannot be read is a failure of the test.
std::vector<H265TestSlice> H265TestSlicesOf(std::span<const uint8_t> stream);

}  // namespace refold

#endif  // REFOLD_TESTONLY_H265_TEST_SLICES_H_
