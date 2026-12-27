// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The files of a CD image as one CHD, and where each of them is in it. The
// sheet that names them (a cue sheet, a GDI or a CloneCD control file) is not
// in the CHD: it has to be kept as it is.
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
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/cd_sheet.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"

namespace refold {

struct DiscSheet {
  CdSheet sheet;
  // The file that may be there too, with the subchannel data of all tracks:
  // only a CloneCD image has one.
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
// that ignore it.
std::optional<size_t> FindDiscFile(std::string_view wanted,
                                   std::span<const std::string> names);

// That of each file of `sheet`. kNotFound if one is not there, and
// kInvalidArgument if two names give the same file, as those of two directories
// can: it cannot be both.
absl::StatusOr<std::vector<size_t>> FindDiscFiles(
    const CdSheet &sheet, std::span<const std::string> names);

struct DiscFile {
  const bedrock::FileDescriptor &file;
  uint64_t size;
};

// A stretch of the image or of the subchannel data that a CHD has.
struct DiscRange {
  bool is_subchannel = false;
  uint64_t offset = 0;
  uint64_t size = 0;

  bool operator==(const DiscRange &) const = default;
};

struct DiscPlan {
  std::vector<ChdTrack> tracks;
  // Of each file of the sheet, in its order, and then of the subchannel data
  // if there is any.
  std::vector<DiscRange> ranges;
};

// `files` are those of `sheet`, in its order, and `subchannel` is null if there
// is none. It reads the first sector of each data track whose mode a CloneCD
// file does not give. The errors are those of ChdTracksOf, and kInvalidArgument
// if the subchannel data does not have 96 bytes for each sector.
absl::StatusOr<DiscPlan> PlanDisc(CdSheet sheet,
                                  std::span<const DiscFile> files,
                                  const DiscFile *absl_nullable subchannel);

// Writes the CHD of the same files to the empty file `out`, and returns how
// many bytes that took.
absl::StatusOr<uint64_t> WriteDisc(const DiscPlan &plan,
                                   std::span<const DiscFile> files,
                                   const DiscFile *absl_nullable subchannel,
                                   const bedrock::FileDescriptor &out);

// Reads the bytes from `offset` of the file that has `range`. kOutOfRange if it
// ends before them.
absl::Status ReadDiscFile(ChdReader &chd, const DiscRange &range,
                          uint64_t offset, std::span<uint8_t> out);

}  // namespace refold

#endif  // REFOLD_DISC_SET_H_
