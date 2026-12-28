// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/h265_test_slices.h"

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "refold/h264_nal.h"
#include "refold/h265_headers.h"
#include "refold/testonly/test_videos.h"

namespace refold {

std::vector<H265TestSlice> H265TestSlicesOf(std::span<const uint8_t> stream) {
  H265ParameterSets sets;
  H265ParameterSets::Before before;
  std::vector<H265TestSlice> slices;
  for (std::span<const uint8_t> bytes : UnitsOf(stream)) {
    std::optional<H265UnitHeader> unit = ReadH265UnitHeader(bytes);
    if (!unit.has_value()) {
      ADD_FAILURE() << "a unit without a header";
      continue;
    }
    std::vector<uint8_t> payload =
        UnescapeNal(bytes.subspan(H265UnitHeader::kSize))
            .value_or(std::vector<uint8_t>());
    sets.Read(unit->type, payload);
    if (!unit->is_slice()) continue;
    std::optional<H265ParameterSets::Slice> slice =
        sets.ReadSlice(*unit, payload, before);
    if (!slice.has_value()) {
      ADD_FAILURE() << "a slice whose header cannot be read";
      continue;
    }
    before.Show(*unit, *slice);
    slices.push_back({.slice = *std::move(slice),
                      .unit = *unit,
                      .payload = std::move(payload)});
  }
  return slices;
}

}  // namespace refold
