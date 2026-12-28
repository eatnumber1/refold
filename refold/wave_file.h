// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_WAVE_FILE_H_
#define REFOLD_WAVE_FILE_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct WaveSamples {
  uint64_t offset = 0;
  uint64_t size = 0;
  uint32_t channels = 0;
  uint32_t rate = 0;
  // Of each sample.
  uint32_t bits = 0;

  bool operator==(const WaveSamples &) const = default;
};

// Where a WAVE file has its samples, if they are whole numbers without
// compression. They go no further than the file does, whatever its header says.
// Empty for any other file, and an error only if it cannot be read.
absl::StatusOr<std::optional<WaveSamples>> FindWaveSamples(const Bytes &file);

// The same if they are those of a CD: two channels of 16 bits at 44,100 Hz.
absl::StatusOr<std::optional<WaveSamples>> FindCdSamples(const Bytes &file);

}  // namespace refold

#endif  // REFOLD_WAVE_FILE_H_
