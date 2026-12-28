// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Sound that a game for the PlayStation family has packed already, made again
// from a record that takes less (refold/adpcm_model.h).
#ifndef REFOLD_ADPCM_PACK_H_
#define REFOLD_ADPCM_PACK_H_

#include <cstddef>
#include <memory>

#include "absl/status/status.h"
#include "bedrock/syscalls.h"
#include "refold/adx_model.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

struct AdpcmPackOptions {
  // This is no part of how chunks are stored. A read makes a whole chunk, and
  // each begins to learn anew.
  size_t chunk_frames = size_t{1} << 14;
};

// Writes the record of `frames`, which are one or more whole ones, to an empty
// file.
absl::Status WriteAdpcm(Computing &computing, const AdpcmPackOptions &options,
                        const Bytes &frames,
                        const bedrock::FileDescriptor &out);

// The same for sound that is packed as CRI ADX (refold/adx_model.h), with as
// many frames of each channel. `chunk_frames` is an even number.
absl::Status WriteAdx(Computing &computing, const AdpcmPackOptions &options,
                      const AdxFormat &format, const Bytes &frames,
                      const bedrock::FileDescriptor &out);

// "adpcm": the frames, from the record. It has no parameters.
std::unique_ptr<const Function> AdpcmFunction();
// "adx": the same for ADX.
std::unique_ptr<const Function> AdxFunction();

}  // namespace refold

#endif  // REFOLD_ADPCM_PACK_H_
