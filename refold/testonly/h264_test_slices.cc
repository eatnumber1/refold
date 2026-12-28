// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h264_test_slices.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "gtest/gtest.h"
#include "refold/h264_headers.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice_data.h"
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
    size_t header = slice->parameters.has_cabac
                        ? H264HeaderSize(slice->header)
                        : slice->header.data_bit / 8;
    std::span<const uint8_t> data = std::span(payload).subspan(header);
    slice->header.data_bit =
        slice->parameters.has_cabac ? 0 : slice->header.data_bit % 8;
    slices.push_back({.slice = *slice, .data = {data.begin(), data.end()}});
  }
  return slices;
}

std::vector<uint8_t> H264BeginningOf(const H264TestSlice &slice) {
  std::span<const uint8_t> beginning =
      std::span(slice.data).first(H264HeaderSize(slice.slice.header));
  std::vector<uint8_t> bytes(beginning.begin(), beginning.end());
  ClearH264Data(slice.slice, bytes);
  return bytes;
}

}  // namespace refold
