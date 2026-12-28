// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the H.264 or H.265 video in a file, for a record of it
// (refold/h264_pack.h and refold/h265_pack.h).
//
// MP4, Matroska, FLV and others keep a stream's units with the length of each
// in front, and its parameter sets in a header that is the same in all of them
// (ISO/IEC 14496-15). So no container is read: units are looked for by that
// form, also in damaged files, and a slice whose data ends where its length
// says is no accident. A file may also be a stream alone, with start codes.
// Whatever is found or not costs only space: the file comes back either way.
#ifndef REFOLD_VIDEO_PACK_H_
#define REFOLD_VIDEO_PACK_H_

#include <cstdint>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/h264_pack.h"
#include "refold/h265_pack.h"

namespace refold {

// Whether `file` has what every H.264 video has: parameter sets where they
// belong. It reads the file up to the first, or
// the first MiB of one that is all units.
absl::StatusOr<bool> HasH264(const Bytes &file);
// The same of H.265.
absl::StatusOr<bool> HasH265(const Bytes &file);

struct VideoPackOptions {
  // Longer units are not looked at.
  uint64_t most_unit = uint64_t{16} << 20;
  // How many bytes of what is no slice in the end may be read for each byte of
  // the file up to there, and how many more.
  uint64_t most_waste = 16;
  uint64_t free_waste = uint64_t{4} << 20;
};

// Gives all of `file` to `writer`, which has got nothing yet. The caller calls
// Finish. Returns how many bytes were read of what was no slice in the end.
absl::StatusOr<uint64_t> PackVideo(const Bytes &file,
                                   const VideoPackOptions &options,
                                   H264PackWriter &writer);
absl::StatusOr<uint64_t> PackVideo(const Bytes &file,
                                   const VideoPackOptions &options,
                                   H265PackWriter &writer);

}  // namespace refold

#endif  // REFOLD_VIDEO_PACK_H_
