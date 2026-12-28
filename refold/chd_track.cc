// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chd_track.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "refold/cd_sheet.h"

namespace refold {
namespace {

using TrackType = CdSheet::TrackType;

// MAME reads a count into an int.
constexpr uint64_t kMaxSectors = std::numeric_limits<int32_t>::max();

struct TypeName {
  std::string_view name;
  TrackType type;
  uint32_t sector_bytes;
};

// As src/lib/util/cdrom.cpp of MAME has them. The first of several names of
// the same type is the one that is written.
constexpr TypeName kTypeNames[] = {
    {"MODE1", TrackType::kMode1, 2048},
    {"MODE1/2048", TrackType::kMode1, 2048},
    {"MODE1_RAW", TrackType::kMode1, 2352},
    {"MODE1/2352", TrackType::kMode1, 2352},
    {"MODE2", TrackType::kMode2, 2336},
    {"MODE2/2336", TrackType::kMode2, 2336},
    {"MODE2_FORM_MIX", TrackType::kMode2, 2336},
    {"MODE2_FORM1", TrackType::kMode2, 2048},
    {"MODE2/2048", TrackType::kMode2, 2048},
    {"MODE2_FORM2", TrackType::kMode2, 2324},
    {"MODE2/2324", TrackType::kMode2, 2324},
    {"MODE2_RAW", TrackType::kMode2, 2352},
    {"MODE2/2352", TrackType::kMode2, 2352},
    {"CDI/2352", TrackType::kMode2, 2352},
    {"AUDIO", TrackType::kAudio, 2352},
};

struct SubchannelName {
  std::string_view name;
  ChdTrack::Subchannel subchannel;
};

constexpr SubchannelName kSubchannelNames[] = {
    {"NONE", ChdTrack::Subchannel::kNone},
    {"RW", ChdTrack::Subchannel::kRw},
    {"RW_RAW", ChdTrack::Subchannel::kRwRaw},
};

std::optional<uint64_t> CountOf(
    const absl::flat_hash_map<std::string_view, std::string_view> &values,
    std::string_view key, std::string_view otherwise) {
  auto place = values.find(key);
  uint64_t count = 0;
  if (!absl::SimpleAtoi(place == values.end() ? otherwise : place->second,
                        &count) ||
      count > kMaxSectors) {
    return std::nullopt;
  }
  return count;
}

}  // namespace

absl::StatusOr<std::string> FormatChdTrack(uint32_t number,
                                           const ChdTrack &track) {
  uint64_t padding = track.gd_padding.value_or(0);
  if (track.sectors == 0 || track.sectors > kMaxSectors ||
      padding > kMaxSectors - track.sectors || track.pregap > kMaxSectors ||
      track.postgap > kMaxSectors ||
      (track.pregap_in_image && track.pregap > track.sectors)) {
    return absl::InvalidArgumentError(
        absl::StrCat("track ", number, " has an impossible length"));
  }
  const SubchannelName *subchannel =
      absl::c_find_if(kSubchannelNames, [&](const SubchannelName &known) {
        return known.subchannel == track.subchannel;
      });
  if (subchannel == std::end(kSubchannelNames)) {
    return absl::InvalidArgumentError("unknown subchannel data");
  }
  for (const TypeName &type : kTypeNames) {
    if (type.type != track.type || type.sector_bytes != track.sector_bytes) {
      continue;
    }
    // As chdman does: V and the type for a gap that is in the image, and MODE1
    // for any other.
    std::string gap_type =
        track.pregap_in_image ? absl::StrCat("V", type.name) : "MODE1";
    return absl::StrCat(
        "TRACK:", number, " TYPE:", type.name, " SUBTYPE:", subchannel->name,
        " FRAMES:", track.sectors + padding,
        track.gd_padding.has_value() ? absl::StrCat(" PAD:", padding) : "",
        " PREGAP:", track.pregap, " PGTYPE:", gap_type,
        " PGSUB:NONE POSTGAP:", track.postgap);
  }
  return absl::InvalidArgumentError(
      absl::StrCat("a CHD has no type for track ", number));
}

absl::StatusOr<ChdTrack> ParseChdTrack(uint32_t number, std::string_view text) {
  absl::flat_hash_map<std::string_view, std::string_view> values;
  for (std::string_view word : absl::StrSplit(text, ' ', absl::SkipEmpty())) {
    values.insert(std::pair<std::string_view, std::string_view>(
        absl::StrSplit(word, absl::MaxSplits(':', 1))));
  }
  std::optional<uint64_t> named = CountOf(values, "TRACK", "");
  std::optional<uint64_t> frames = CountOf(values, "FRAMES", "");
  std::optional<uint64_t> padding = CountOf(values, "PAD", "0");
  // Old files have no gaps.
  std::optional<uint64_t> pregap = CountOf(values, "PREGAP", "0");
  std::optional<uint64_t> postgap = CountOf(values, "POSTGAP", "0");
  if (named != number || !frames.has_value() || !padding.has_value() ||
      *padding > *frames || !pregap.has_value() || !postgap.has_value()) {
    return absl::DataLossError(
        absl::StrCat("the CHD's text for track ", number, " is damaged"));
  }
  const SubchannelName *subchannel =
      absl::c_find_if(kSubchannelNames, [&](const SubchannelName &known) {
        return known.name == values["SUBTYPE"];
      });
  if (subchannel == std::end(kSubchannelNames)) {
    return absl::DataLossError(absl::StrCat(
        "track ", number, " of the CHD has unknown subchannel data"));
  }
  for (const TypeName &type : kTypeNames) {
    if (type.name != values["TYPE"]) continue;
    return ChdTrack{
        .type = type.type,
        .sector_bytes = type.sector_bytes,
        .sectors = *frames - *padding,
        .pregap = *pregap,
        .pregap_in_image = *pregap != 0 && values["PGTYPE"].starts_with('V'),
        .postgap = *postgap,
        .subchannel = subchannel->subchannel,
        .gd_padding = values.contains("PAD") ? padding : std::nullopt};
  }
  return absl::DataLossError(
      absl::StrCat("track ", number, " of the CHD has an unknown type"));
}

absl::StatusOr<std::vector<ChdTrack>> ChdTracksOf(
    const CdSheet &sheet, std::span<const uint64_t> file_bytes) {
  if (file_bytes.size() != sheet.files.size()) {
    return absl::InvalidArgumentError("not a length for each file");
  }
  for (const CdSheet::File &file : sheet.files) {
    if (file.kind != CdSheet::FileKind::kBinary) {
      return absl::UnimplementedError(
          "a file that is not of little-endian sectors");
    }
  }

  std::vector<ChdTrack> tracks;
  // The file that the tracks have come to, and how much of it is theirs.
  uint32_t file = 0;
  uint64_t used_bytes = 0;
  uint64_t used_sectors = 0;
  for (size_t i = 0; i < sheet.tracks.size(); ++i) {
    const CdSheet::Track &from = sheet.tracks[i];
    auto error = [&](std::string_view what) {
      return absl::UnimplementedError(
          absl::StrCat("track ", from.number, ": ", what));
    };
    auto too_short = [&] {
      return absl::InvalidArgumentError(
          absl::StrCat("track ", from.number, " ends before an index of it"));
    };
    // Only a GDI has addresses.
    bool is_gd = from.address.has_value();
    if (from.type == TrackType::kCdg ||
        (from.type == TrackType::kData && !is_gd)) {
      return error("its subchannel data or its mode is not known");
    }
    ChdTrack track = {
        // A CHD has no name for CD-i, whose sectors are of mode 2.
        .type = from.type == TrackType::kCdi    ? TrackType::kMode2
                : from.type == TrackType::kData ? TrackType::kMode1
                                                : from.type,
        .sector_bytes = from.sector_bytes,
        .pregap = from.pregap,
        .postgap = from.postgap};
    // Gives the track what is left of the file, and goes to the next one.
    auto end_file = [&] {
      uint64_t left = file_bytes[file] - used_bytes;
      track.sectors += left / track.sector_bytes;
      ++file;
      used_bytes = 0;
      used_sectors = 0;
      return left % track.sector_bytes == 0;
    };

    const CdSheet::Index &start = from.indexes.front();
    if (start.file != file || start.sector != used_sectors) {
      return error("sectors before it belong to no track");
    }
    uint64_t last_index = 0;
    for (const CdSheet::Index &index : from.indexes) {
      if (index.file != file) {
        if (index.file != file + 1 || index.sector != 0) {
          return error("sectors within it belong to no index");
        }
        if (!end_file()) return error("a file ends within a sector");
        if (last_index > track.sectors) return too_short();
      }
      last_index = track.sectors + index.sector - used_sectors;
      if (start.number != 0 || index.number != 1) continue;
      if (from.pregap != 0) return error("a gap both in a file and not");
      track.pregap = last_index;
      track.pregap_in_image = track.pregap != 0;
    }

    if (i + 1 < sheet.tracks.size() &&
        sheet.tracks[i + 1].indexes.front().file == file) {
      uint64_t sectors =
          sheet.tracks[i + 1].indexes.front().sector - used_sectors;
      if (sectors > (file_bytes[file] - used_bytes) / track.sector_bytes) {
        return absl::InvalidArgumentError(
            absl::StrCat("the file ends within track ", from.number));
      }
      track.sectors += sectors;
      used_bytes += sectors * track.sector_bytes;
      used_sectors += sectors;
    } else if (!end_file()) {
      return error("its file ends within a sector");
    }
    // Two tracks at one place, or an index past the end of the file.
    if (last_index >= track.sectors) return too_short();
    if (from.address.has_value()) {
      track.gd_padding = 0;
      if (i + 1 < sheet.tracks.size()) {
        uint64_t end = *from.address + track.sectors;
        uint64_t next = sheet.tracks[i + 1].address.value_or(0);
        if (next < end) return error("it goes on past the start of the next");
        track.gd_padding = next - end;
      }
    }
    tracks.push_back(track);
  }
  if (file != sheet.files.size()) {
    return absl::UnimplementedError("a file that belongs to no track");
  }
  return tracks;
}

}  // namespace refold
