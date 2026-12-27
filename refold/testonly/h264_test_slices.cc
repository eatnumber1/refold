// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h264_test_slices.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "gtest/gtest.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/testonly/test_videos.h"

namespace refold {

std::vector<H264TestSlice> H264TestSlicesOf(std::span<const uint8_t> stream) {
  H264ParameterSets sets;
  std::vector<H264TestSlice> slices;
  for (std::span<const uint8_t> unit : UnitsOf(stream)) {
    std::vector<uint8_t> payload =
        UnescapeNal(unit.subspan(1)).value_or(std::vector<uint8_t>());
    uint32_t type = unit[0] & 31U;
    sets.Read(type, payload);
    if (type != 1 && type != 5) continue;
    std::optional<H264ParameterSets::Slice> slice =
        sets.ReadSlice(type, unit[0] >> 5 & 3U, payload);
    if (!slice.has_value()) {
      ADD_FAILURE() << "a slice whose header cannot be read";
      continue;
    }
    std::span<const uint8_t> data =
        std::span(payload).subspan((slice->header.data_bit + 7) / 8);
    slices.push_back({.slice = *slice, .data = {data.begin(), data.end()}});
  }
  return slices;
}

}  // namespace refold
