// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_WAVE_FILE_H_
#define REFOLD_WAVE_FILE_H_

#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"

namespace refold {

struct WaveSamples {
  uint64_t offset = 0;
  uint64_t size = 0;

  bool operator==(const WaveSamples &) const = default;
};

// Where a WAVE file of `size` bytes has the samples of a CD: two channels of 16
// bits at 44,100 Hz, uncompressed. They go no further than the file does,
// whatever its header says. Empty for any other file, and an error only if it
// cannot be read.
absl::StatusOr<std::optional<WaveSamples>> FindCdSamples(
    const bedrock::FileDescriptor &file, uint64_t size);

}  // namespace refold

#endif  // REFOLD_WAVE_FILE_H_
