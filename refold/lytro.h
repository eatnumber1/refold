// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Where a photo of Lytro's Illum camera, an .lfr file, has the samples of its
// sensor. The file is a list of sections, each with its size. One of them has
// the samples, without compression, and others are JSON, which says how many
// there are.
#ifndef REFOLD_LYTRO_H_
#define REFOLD_LYTRO_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct LytroPicture {
  uint64_t offset = 0;
  // 5 bytes for 4 samples (refold/ten_bits.h).
  uint64_t size = 0;
  uint64_t width = 0;
  uint64_t rows = 0;
};

// The first section with as many bytes as the samples of a width and a height
// in the file take. nullopt if there is none, or this is no such file.
absl::StatusOr<std::optional<LytroPicture>> FindLytroPicture(const Bytes &file);

}  // namespace refold

#endif  // REFOLD_LYTRO_H_
