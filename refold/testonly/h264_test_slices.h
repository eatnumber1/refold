// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The slices of a test video, for tests of what stores them.
#ifndef REFOLD_TESTONLY_H264_TEST_SLICES_H_
#define REFOLD_TESTONLY_H264_TEST_SLICES_H_

#include <cstdint>
#include <span>
#include <vector>

#include "refold/h264_headers.h"

namespace refold {

struct H264TestSlice {
  H264ParameterSets::Slice slice;
  // From the first byte on that has some of the data: `slice.header.data_bit`
  // says where in it.
  std::vector<uint8_t> data;
};

// The bits of the header that `slice.data` begins with, to go on after them.
std::vector<uint8_t> H264BeginningOf(const H264TestSlice &slice);

// Those of a stream with start codes. A slice whose header cannot be read is a
// failure of the test.
std::vector<H264TestSlice> H264TestSlicesOf(std::span<const uint8_t> stream);

}  // namespace refold

#endif  // REFOLD_TESTONLY_H264_TEST_SLICES_H_
