// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds CRI ADX sound (refold/adx_model.h) in any file, by its headers. Games
// often keep many such files in one.
#ifndef REFOLD_ADX_FIND_H_
#define REFOLD_ADX_FIND_H_

#include <cstdint>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/adx_model.h"
#include "refold/core/bytes.h"

namespace refold {

// The frames behind a header: one or more of each channel, all whole.
struct AdxSound {
  uint64_t offset = 0;
  uint64_t size = 0;
  AdxFormat format;
  bool operator==(const AdxSound &) const = default;
};

// In order, and none over another.
absl::StatusOr<std::vector<AdxSound>> FindAdx(const Bytes &bytes);

}  // namespace refold

#endif  // REFOLD_ADX_FIND_H_
