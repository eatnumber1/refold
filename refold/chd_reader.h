// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the image of a CD out of a CHD, at any place: the sectors of its
// tracks one after the other, as a cue sheet's one binary file has them.
#ifndef REFOLD_CHD_READER_H_
#define REFOLD_CHD_READER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "libchdr/chd.h"
#include "refold/chd_track.h"
#include "refold/sdk.h"

namespace refold {

class ChdReader {
 public:
  // `file` must outlive the reader. kInvalidArgument if it is not a CHD of a
  // CD, kUnimplemented for one that needs a parent or is not compressed, for a
  // version before 5.
  static absl::StatusOr<ChdReader> Open(const bedrock::FileDescriptor &file);

  std::span<const ChdTrack> tracks() const { return tracks_; }
  uint64_t image_bytes() const { return image_bytes_; }
  uint64_t subchannel_bytes() const { return subchannel_bytes_; }

  // Fills `out` with the image's bytes from `offset`. The CRC-16 of each hunk
  // that it decodes is checked. kOutOfRange if the image ends before.
  absl::Status Read(uint64_t offset, std::span<uint8_t> out);

  // The same of the subchannel data of the tracks that have it, 96 bytes for
  // each sector: the .sub file of a CloneCD image.
  absl::Status ReadSubchannel(uint64_t offset, std::span<uint8_t> out);

  // Reads all of the CHD and compares its SHA-1, for whoever needs more than
  // the CRC-16 of each hunk: kDataLoss if it differs. kUnimplemented if a frame
  // has bytes where its track says that there are none, which the reads do not
  // show. chdman makes such a file of a cue sheet of a GD-ROM whose first track
  // of high density has a gap: that gap comes after the padding, and what is
  // read in its place is wrong. So nothing may be made from the reads alone
  // before this passes. It does not compare the texts of the tracks, which can
  // say more than tracks() does.
  absl::Status Check();

 private:
  // What libchdr reads the file through.
  struct Input {
    const bedrock::FileDescriptor &file;
    uint64_t position = 0;
    // The first error that libchdr only sees as a short read.
    absl::Status status = absl::OkStatus();
  };
  struct Close {
    void operator()(chd_file *absl_nonnull chd) const { chd_close(chd); }
  };
  static const core_file_callbacks kCallbacks;

  explicit ChdReader(std::unique_ptr<Input> input) : input_(std::move(input)) {}

  absl::Status ReadHeader(std::span<uint8_t, 124> header);
  absl::Status ReadTracks(std::span<const uint8_t, 124> header);
  absl::Status CheckMap() const;
  // Of `operation`: the error of the file, if that was the reason.
  absl::Status ErrorOf(chd_error error, std::string_view operation);
  absl::Status LoadHunk(uint64_t hunk);
  // The frame, which is valid until the next one is loaded.
  absl::StatusOr<std::span<const uint8_t>> LoadFrame(uint64_t frame);

  // Before chd_, which uses it to its end.
  std::unique_ptr<Input> input_;
  std::unique_ptr<chd_file, Close> chd_;
  std::vector<ChdTrack> tracks_;
  uint64_t image_bytes_ = 0;
  uint64_t subchannel_bytes_ = 0;
  uint64_t frames_ = 0;
  uint64_t hunk_frames_ = 0;
  Sha1Digest raw_sha1_{};
  // The last hunk that was decoded.
  std::vector<uint8_t> hunk_;
  std::optional<uint64_t> loaded_;
};

}  // namespace refold

#endif  // REFOLD_CHD_READER_H_
