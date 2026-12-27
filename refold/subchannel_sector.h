// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One step of the format in subchannel_codec.h: a sector as its difference from
// what was predicted, and back. That each sector comes back is proven
// (refold/core/proof/subchannel_sector_proof.cc).
#ifndef REFOLD_SUBCHANNEL_SECTOR_H_
#define REFOLD_SUBCHANNEL_SECTOR_H_

#include <cstdint>
#include <optional>
#include <span>

#include "refold/subchannel_predictor.h"

namespace refold {

struct SplitSubchannel {
  // A SubchannelKind.
  uint8_t kind = 0;
  // Exclusive or.
  SubchannelSector difference = {};
};

// Of `sector`, which `predictor` then goes on from: the kind that predicts it
// best, and what is left.
SplitSubchannel SplitSubchannelSector(
    SubchannelPredictor &predictor,
    std::span<const uint8_t, kSubchannelBytes> sector);

// The reverse, with a predictor that has seen the same sectors. Nothing if the
// kind is unknown.
std::optional<SubchannelSector> RebuildSubchannelSector(
    SubchannelPredictor &predictor, uint8_t kind,
    std::span<const uint8_t, kSubchannelBytes> difference);

}  // namespace refold

#endif  // REFOLD_SUBCHANNEL_SECTOR_H_
