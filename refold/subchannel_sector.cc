// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/subchannel_sector.h"

#include <cstdint>
#include <optional>
#include <span>

#include "absl/algorithm/container.h"
#include "refold/subchannel_predictor.h"

namespace refold {
namespace {

SubchannelSector Difference(const SubchannelSector &a,
                            std::span<const uint8_t, kSubchannelBytes> b) {
  SubchannelSector difference;
  absl::c_transform(a, b, difference.begin(), [](uint8_t x, uint8_t y) {
    return static_cast<uint8_t>(x ^ y);
  });
  return difference;
}

}  // namespace

SplitSubchannel SplitSubchannelSector(
    SubchannelPredictor &predictor,
    std::span<const uint8_t, kSubchannelBytes> sector) {
  SubchannelKind kind = predictor.KindOf(sector);
  SplitSubchannel split = {
      .kind = static_cast<uint8_t>(kind),
      .difference = Difference(predictor.Predict(kind), sector)};
  predictor.Update(sector);
  return split;
}

std::optional<SubchannelSector> RebuildSubchannelSector(
    SubchannelPredictor &predictor, uint8_t kind,
    std::span<const uint8_t, kSubchannelBytes> difference) {
  if (kind >= kSubchannelKinds) return std::nullopt;
  SubchannelSector sector = Difference(
      predictor.Predict(static_cast<SubchannelKind>(kind)), difference);
  predictor.Update(sector);
  return sector;
}

}  // namespace refold
