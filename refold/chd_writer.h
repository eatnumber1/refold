// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the image of a CD as a CHD: version 5, with LZMA for data and FLAC for
// audio, so that other programs can use the file too.
#ifndef REFOLD_CHD_WRITER_H_
#define REFOLD_CHD_WRITER_H_

#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/chd_track.h"

namespace refold {

// Writes `image`, which is the sectors of `tracks` one after the other with
// little-endian audio, to the empty file `out`, and returns how many bytes that
// took. `subchannel` has the subchannel data of the tracks that have it, and is
// null if none does. The header comes last, so that a file that was not
// finished is no CHD. kInvalidArgument if the image or the subchannel data is
// not as long as its tracks, or if a CHD cannot describe one. It does not check
// the result: read it back with ChdReader before anything depends on it.
absl::StatusOr<uint64_t> WriteChd(std::span<const ChdTrack> tracks,
                                  ByteSource &image,
                                  ByteSource *absl_nullable subchannel,
                                  const bedrock::FileDescriptor &out);

}  // namespace refold

#endif  // REFOLD_CHD_WRITER_H_
