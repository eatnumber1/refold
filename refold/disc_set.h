// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of a CD image as one CHD, and where each of them is in it. The
// sheet that names them (a cue sheet, a GDI or a CloneCD control file) is not
// in the CHD: it has to be kept as it is. Neither is subchannel data, which
// subchannel_codec.h makes far smaller than a CHD can. WriteChd makes a CHD
// that has it too, for other programs.
//
// Nothing here opens a file by its name or decides that the CHD may take the
// place of the files: whoever does must first read each of them back and
// compare it.
#ifndef REFOLD_DISC_SET_H_
#define REFOLD_DISC_SET_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/core/bytes.h"

namespace refold {

struct DiscSheet {
  CdSheet sheet;
  // The file that may be there too, with the subchannel data of the disc: only
  // a CloneCD image has one.
  std::optional<std::string> subchannel_name;
};

// The sheet of a file with the name `name`, whose extension says which kind it
// is. kInvalidArgument for another extension and for what is no such sheet.
absl::StatusOr<DiscSheet> ParseDiscSheet(std::string_view name,
                                         std::string_view text);

// Which of the `names` in the sheet's directory is the one that it calls
// `wanted`. A directory in that name is passed over: it is mostly one of
// another machine. If no name is the same, it is the only one that differs just
// in the case of ASCII letters, since most sheets were written for file systems
// that ignore it. kInvalidArgument if several do.
absl::StatusOr<std::optional<size_t>> FindDiscFile(
    std::string_view wanted, std::span<const std::string> names);

// That of each file of `sheet`, if it is there. kInvalidArgument if two names
// give the same file, as those of two directories can: it cannot be both.
absl::StatusOr<std::vector<std::optional<size_t>>> FindDiscFiles(
    const CdSheet &sheet, std::span<const std::string> names);

// Tracks were often compressed after the sheet was written. For each audio file
// that is not in `found`, the answer of FindDiscFiles, this is the one of the
// same name with the extension of another kind of audio file: the first of
// .wav, .aif, .aiff, .ape, .flac, .wv, .tta, .mp3 and .ogg that is there and
// that the sheet does not name itself. It is only a guess, so it is none if it
// is not clear which file it would be, or two names would have the same one.
std::vector<std::optional<size_t>> FindOtherForms(
    const CdSheet &sheet, std::span<const std::optional<size_t>> found,
    std::span<const std::string> names);

// The files of a sheet, in its order, with null for one that is not there.
using DiscFiles = std::span<const Bytes *absl_nullable const>;

// A stretch of a file.
struct DiscPiece {
  // Whether the CHD's image has it. If not, it has to be stored on its own.
  bool in_chd = false;
  // In the CHD's image, or else in the file itself.
  uint64_t offset = 0;
  uint64_t size = 0;

  bool operator==(const DiscPiece &) const = default;
};

struct DiscPlan {
  std::vector<ChdTrack> tracks;
  // For each file of the sheet, in its order, the pieces that make it up, one
  // after the other.
  std::vector<std::vector<DiscPiece>> files;
};

// A file that is not there has no pieces. It reads the first sector of each
// data track whose mode a CloneCD file does not give, and the headers of audio
// files.
//
// Of a WAVE file with the samples of a CD, the whole sectors go into the CHD.
// Any other audio file stays out of it, and so does a damaged file without one
// whole sector and what a file has after its last whole sector. A file may end
// before tracks that the sheet says are in it: the CHD has what is there. The
// errors are those of ChdTracksOf, and kUnimplemented if there is nothing for a
// CHD.
absl::StatusOr<DiscPlan> PlanDisc(CdSheet sheet, DiscFiles files);

// Writes the CHD of the same files to the empty file `out`, and returns how
// many bytes that took. ChdReader::Read then gives each piece that is in it.
absl::StatusOr<uint64_t> WriteDisc(const DiscPlan &plan, DiscFiles files,
                                   const bedrock::FileDescriptor &out);

}  // namespace refold

#endif  // REFOLD_DISC_SET_H_
