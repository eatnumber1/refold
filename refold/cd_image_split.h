// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes a raw image of a CD, of sectors of 2352 bytes, apart into what has to
// be stored: what each sector holds, and a small record of what the sectors
// are. The rest of a sector is computed from those (cd_sector.h).
//
// Unlike a CHD it needs no sheet, what is stored can be packed in blocks of any
// size, and the data is what an .iso of the disc has.
#ifndef REFOLD_CD_IMAGE_SPLIT_H_
#define REFOLD_CD_IMAGE_SPLIT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "absl/status/statusor.h"
#include "refold/cd_runs.h"
#include "refold/cd_sector.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

// Of a file's first bytes, how many the two below look at, if it has them.
inline constexpr size_t kCdImageFrontBytes = 2 * kCdSectorBytes;

// Whether a file begins with a data sector.
bool IsRawCdImage(std::span<const uint8_t> front);
// Whether it does, and the next sector is where it is without subchannel data
// between the two.
bool IsPlainCdImage(std::span<const uint8_t> front);

struct SplitCd {
  // How the image is made of the streams.
  std::string record;
  // All the streams, one after another. It reads the image, and each stream
  // reads it.
  std::unique_ptr<const Bytes> all_streams;
  // By the number of the CdStream. Null for an empty one.
  std::array<std::unique_ptr<const Bytes>, kCdStreams> streams;
  uint64_t sectors = 0;
  // Of them, those of the kind kAudio, and of kWhole.
  uint64_t audio_sectors = 0;
  uint64_t whole_sectors = 0;
  // Whether a sector that kData does not have lies before one that it has, so
  // that places in it are not those on the disc.
  bool data_has_gaps = false;
};

// Reads `image` once, which must outlive the streams. Any bytes are an image:
// what is no sector as it should be is kept whole. kInvalidArgument if the
// image has more runs of sectors than a record may.
absl::StatusOr<SplitCd> SplitCdImage(const Bytes &image);

// "cd-image": the image. The inputs are the record and then the streams that
// are not empty, in their order. It has no parameters.
std::unique_ptr<const Function> CdImageFunction();
// Far more than any image has. Records are held in memory, and their runs.
inline constexpr uint64_t kMostCdImageRuns = uint64_t{1} << 20;

}  // namespace refold

#endif  // REFOLD_CD_IMAGE_SPLIT_H_
