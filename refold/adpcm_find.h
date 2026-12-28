// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds sound of the PlayStation family (refold/adpcm_model.h) in any file.
// Games keep it without a name for it, and often behind each other in one file,
// so it is known by what its frames look like.
#ifndef REFOLD_ADPCM_FIND_H_
#define REFOLD_ADPCM_FIND_H_

#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

// One or more whole frames.
struct AdpcmSound {
  uint64_t offset = 0;
  uint64_t size = 0;
  bool operator==(const AdpcmSound &) const = default;
};

// In order, and none over another. One that says where it ends is given alone
// unless it is very short, and a long one in parts, so that they are the same
// wherever they are. Other data
// may look like sound too.
absl::StatusOr<std::vector<AdpcmSound>> FindAdpcm(const Bytes &bytes);

}  // namespace refold

#endif  // REFOLD_ADPCM_FIND_H_
