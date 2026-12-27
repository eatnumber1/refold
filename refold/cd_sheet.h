// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the text file that says which files make up the image of a CD and where
// its tracks are: a cue sheet, a GDI or a CloneCD control file. It keeps only
// that. The rest (titles, catalogue numbers, flags) is in the text file, which
// is part of the image and has to be stored as it is.
#ifndef REFOLD_CD_SHEET_H_
#define REFOLD_CD_SHEET_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace refold {

struct CdSheet {
  enum class FileKind : uint8_t {
    // Sectors, with audio in little-endian samples.
    kBinary,
    // Sectors, with audio in big-endian samples.
    kMotorola,
    // An audio file: WAVE, MP3 or AIFF in a cue sheet. Programs also write
    // WAVE for FLAC and others.
    kAudioFile,
  };
  struct File {
    // The bytes in the sheet: normally relative to its directory, but some
    // sheets have a whole path. Two files may have the same name.
    std::string name;
    FileKind kind = FileKind::kBinary;

    bool operator==(const File &) const = default;
  };

  enum class TrackType : uint8_t {
    kAudio,
    // Audio with subchannel data in each sector.
    kCdg,
    kMode1,
    kMode2,
    kCdi,
    // Data of a mode that the sheet does not give.
    kData,
  };
  // A place in a file.
  struct Index {
    // 0 is the gap before the track, 1 its start.
    uint32_t number = 0;
    // In CdSheet::files.
    uint32_t file = 0;
    // In sectors: 75 to the second of an audio file.
    uint64_t sector = 0;

    bool operator==(const Index &) const = default;
  };
  struct Track {
    uint32_t number = 0;
    TrackType type = TrackType::kAudio;
    // Of each sector in the file.
    uint32_t sector_bytes = 0;
    // A cue sheet of several sessions has them in remarks (REM SESSION 02).
    uint32_t session = 1;
    // Where the track starts on the disc, in a GDI.
    std::optional<uint64_t> address = std::nullopt;
    // Sectors of silence before and after the track that are in no file.
    uint64_t pregap = 0;
    uint64_t postgap = 0;
    // Has the one with the number 1.
    std::vector<Index> indexes;

    bool operator==(const Track &) const = default;
  };

  std::vector<File> files;
  std::vector<Track> tracks;
};

// kInvalidArgument if the text is not such a sheet, or has a command that is
// not known, so that nothing about the layout is passed over.
absl::StatusOr<CdSheet> ParseCue(std::string_view text);
absl::StatusOr<CdSheet> ParseGdi(std::string_view text);

// A CloneCD file does not name its image: that has the same name with .img
// instead of .ccd, and is `image_name` here. kUnimplemented for a disc of
// several sessions.
absl::StatusOr<CdSheet> ParseCcd(std::string_view text,
                                 std::string_view image_name);

}  // namespace refold

#endif  // REFOLD_CD_SHEET_H_
