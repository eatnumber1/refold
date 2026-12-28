// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A track of a CD in a CHD (MAME's compressed disc image), and the line of
// text that describes it there.
#ifndef REFOLD_CHD_TRACK_H_
#define REFOLD_CHD_TRACK_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/cd_sheet.h"

namespace refold {

// A CHD of a CD has frames of a sector and its subchannel data, 8 to a hunk,
// which is what is compressed together. A shorter sector has zeros after it.
inline constexpr size_t kChdSectorBytes = 2352;
inline constexpr size_t kChdSubchannelBytes = 96;
inline constexpr size_t kChdFrameBytes = kChdSectorBytes + kChdSubchannelBytes;
inline constexpr size_t kChdHunkFrames = 8;
inline constexpr size_t kChdHunkBytes = kChdFrameBytes * kChdHunkFrames;
// Each track is filled up to a multiple of this many frames.
inline constexpr uint64_t kChdTrackPadding = 4;
inline constexpr size_t kChdMaxTracks = 99;
// A CD's addresses reach 450,000 sectors, but a DVD may have a sheet too, and
// 4,173,824 in two layers.
inline constexpr uint64_t kChdMaxFrames = uint64_t{1} << 24;
// As many as the longest has with kChdHunkFrames. The whole map of them is read
// to open a CHD.
inline constexpr uint64_t kChdMostHunks = kChdMaxFrames / kChdHunkFrames;

struct ChdTrack {
  // The names say what the bytes are, and nothing here depends on it.
  enum class Subchannel : uint8_t {
    kNone,
    // Corrected data of the channels R to W, each byte with a bit of each.
    kRw,
    // All channels as they were read, 12 bytes of each: a CloneCD .sub file.
    kRwRaw,
  };

  CdSheet::TrackType type = CdSheet::TrackType::kAudio;
  uint32_t sector_bytes = 0;
  // The sectors that the image has of the track.
  uint64_t sectors = 0;
  // The gap before the track, and whether `sectors` begins with it.
  uint64_t pregap = 0;
  bool pregap_in_image = false;
  uint64_t postgap = 0;
  Subchannel subchannel = Subchannel::kNone;
  // Every track of a GD-ROM has this, and none of a CD: the sectors from its
  // end to the next track, which no file has and which are zeros in the CHD.
  std::optional<uint64_t> gd_padding = std::nullopt;

  uint64_t image_bytes() const { return sectors * sector_bytes; }
  uint64_t subchannel_bytes() const {
    return subchannel == Subchannel::kNone ? 0 : sectors * kChdSubchannelBytes;
  }
  uint64_t padded_frames() const {
    return (sectors + gd_padding.value_or(0) + kChdTrackPadding - 1) /
           kChdTrackPadding * kChdTrackPadding;
  }

  bool operator==(const ChdTrack &) const = default;
};

// The text for the track with the number `number`, which for one of a GD-ROM
// goes under another tag. kInvalidArgument for a track that a CHD cannot
// describe.
absl::StatusOr<std::string> FormatChdTrack(uint32_t number,
                                           const ChdTrack &track);

// The track of such a text. kDataLoss if it is not one, or not for `number`.
absl::StatusOr<ChdTrack> ParseChdTrack(uint32_t number, std::string_view text);

// The tracks of a sheet whose files have the lengths `file_bytes`. Their image
// is the bytes of those files, one after the other: a gap at the end of the
// file before its track is in the image too. The data tracks of a GDI, which
// does not give their mode, are of mode 1, as for chdman. kUnimplemented for
// files that are not of little-endian sectors, tracks with subchannel data or
// of a mode that a CloneCD file does not give, bytes that belong to no track,
// and a track with one gap in a file and another that is not.
absl::StatusOr<std::vector<ChdTrack>> ChdTracksOf(
    const CdSheet &sheet, std::span<const uint64_t> file_bytes);

}  // namespace refold

#endif  // REFOLD_CHD_TRACK_H_
