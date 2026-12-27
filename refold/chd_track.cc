// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chd_track.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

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
  if (track.sectors == 0 || track.sectors > kMaxSectors ||
      track.pregap > kMaxSectors || track.postgap > kMaxSectors ||
      (track.pregap_in_image && track.pregap > track.sectors)) {
    return absl::InvalidArgumentError(
        absl::StrCat("track ", number, " has an impossible length"));
  }
  for (const TypeName &type : kTypeNames) {
    if (type.type != track.type || type.sector_bytes != track.sector_bytes) {
      continue;
    }
    // As chdman does: V and the type for a gap that is in the image, and MODE1
    // for any other.
    std::string gap_type =
        track.pregap_in_image ? absl::StrCat("V", type.name) : "MODE1";
    return absl::StrCat("TRACK:", number, " TYPE:", type.name,
                        " SUBTYPE:NONE FRAMES:", track.sectors,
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
  std::optional<uint64_t> sectors = CountOf(values, "FRAMES", "");
  // Old files have no gaps.
  std::optional<uint64_t> pregap = CountOf(values, "PREGAP", "0");
  std::optional<uint64_t> postgap = CountOf(values, "POSTGAP", "0");
  if (named != number || !sectors.has_value() || !pregap.has_value() ||
      !postgap.has_value()) {
    return absl::DataLossError(
        absl::StrCat("the CHD's text for track ", number, " is damaged"));
  }
  if (values["SUBTYPE"] != "NONE") {
    return absl::UnimplementedError(
        absl::StrCat("track ", number, " of the CHD has subchannel data"));
  }
  for (const TypeName &type : kTypeNames) {
    if (type.name != values["TYPE"]) continue;
    return ChdTrack{
        .type = type.type,
        .sector_bytes = type.sector_bytes,
        .sectors = *sectors,
        .pregap = *pregap,
        .pregap_in_image = *pregap != 0 && values["PGTYPE"].starts_with('V'),
        .postgap = *postgap};
  }
  return absl::DataLossError(
      absl::StrCat("track ", number, " of the CHD has an unknown type"));
}

}  // namespace refold
