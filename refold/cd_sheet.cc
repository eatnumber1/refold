// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_sheet.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace refold {
namespace {

using File = CdSheet::File;
using FileKind = CdSheet::FileKind;
using Index = CdSheet::Index;
using Track = CdSheet::Track;
using TrackType = CdSheet::TrackType;

// The two digits that a track number has on the disc (ECMA-130, section 22).
constexpr uint32_t kMaxTrack = 99;
constexpr uint32_t kRawSectorBytes = 2352;
constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";

// A sheet names files and works, so an error says where it is and not what
// stands there.
absl::Status LineError(size_t line, std::string_view what) {
  return absl::InvalidArgumentError(absl::StrCat("line ", line, ": ", what));
}

struct Line {
  // From 1.
  size_t number;
  // Without white space around it, and not empty.
  std::string_view text;
};

std::vector<Line> LinesOf(std::string_view text) {
  absl::ConsumePrefix(&text, kByteOrderMark);
  // Programs for DOS ended a text with Ctrl-Z, and with zeros after it.
  while (text.ends_with('\0') || text.ends_with('\x1A')) text.remove_suffix(1);
  std::vector<Line> lines;
  size_t number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty()) lines.push_back({.number = number, .text = line});
  }
  return lines;
}

// Takes the first word, and the white space after it, off `text`.
std::string_view TakeWord(std::string_view &text) {
  size_t end = 0;
  while (end < text.size() &&
         !absl::ascii_isspace(static_cast<unsigned char>(text[end]))) {
    ++end;
  }
  std::string_view word = text.substr(0, end);
  text = absl::StripLeadingAsciiWhitespace(text.substr(end));
  return word;
}

struct TrackFormat {
  std::string_view name;
  TrackType type;
  uint32_t sector_bytes;
};

constexpr TrackFormat kTrackFormats[] = {
    {"AUDIO", TrackType::kAudio, 2352},
    {"CDG", TrackType::kCdg, 2448},
    {"MODE1/2048", TrackType::kMode1, 2048},
    {"MODE1/2352", TrackType::kMode1, 2352},
    {"MODE2/2048", TrackType::kMode2, 2048},
    {"MODE2/2324", TrackType::kMode2, 2324},
    {"MODE2/2336", TrackType::kMode2, 2336},
    {"MODE2/2352", TrackType::kMode2, 2352},
    {"CDI/2336", TrackType::kCdi, 2336},
    {"CDI/2352", TrackType::kCdi, 2352},
};

struct FileType {
  std::string_view name;
  FileKind kind;
};

constexpr FileType kFileTypes[] = {
    {"BINARY", FileKind::kBinary},  {"MOTOROLA", FileKind::kMotorola},
    {"WAVE", FileKind::kAudioFile}, {"MP3", FileKind::kAudioFile},
    {"AIFF", FileKind::kAudioFile},
};

// The commands of a cue sheet that say nothing about where the sectors are.
constexpr std::string_view kOtherCommands[] = {
    "ARRANGER", "CATALOG", "CDTEXTFILE", "COMPOSER",   "FLAGS",
    "ISRC",     "MESSAGE", "PERFORMER",  "SONGWRITER", "TITLE",
};

// "mm:ss:ff" as a number of sectors, with 75 to the second.
std::optional<uint64_t> ParseTime(std::string_view text) {
  std::vector<std::string_view> parts = absl::StrSplit(text, ':');
  uint32_t minutes = 0;
  uint32_t seconds = 0;
  uint32_t frames = 0;
  if (parts.size() != 3 || !absl::SimpleAtoi(parts[0], &minutes) ||
      !absl::SimpleAtoi(parts[1], &seconds) ||
      !absl::SimpleAtoi(parts[2], &frames) || seconds >= 60 || frames >= 75) {
    return std::nullopt;
  }
  return (uint64_t{minutes} * 60 + seconds) * 75 + frames;
}

class CueParser {
 public:
  absl::StatusOr<CdSheet> Parse(std::string_view text) {
    for (const Line &line : LinesOf(text)) {
      line_ = line.number;
      RETURN_IF_ERROR(Command(line.text));
    }
    RETURN_IF_ERROR(EndTrack());
    if (sheet_.tracks.empty()) return Error("the sheet ends without a track");
    return std::move(sheet_);
  }

 private:
  absl::Status Error(std::string_view what) const {
    return LineError(line_, what);
  }

  absl::Status Command(std::string_view text) {
    std::string_view command = TakeWord(text);
    if (absl::EqualsIgnoreCase(command, "FILE")) return AddFile(text);
    if (absl::EqualsIgnoreCase(command, "TRACK")) return AddTrack(text);
    if (absl::EqualsIgnoreCase(command, "INDEX")) return AddIndex(text);
    if (absl::EqualsIgnoreCase(command, "PREGAP")) {
      return SetGap(text, &Track::pregap);
    }
    if (absl::EqualsIgnoreCase(command, "POSTGAP")) {
      return SetGap(text, &Track::postgap);
    }
    if (absl::EqualsIgnoreCase(command, "REM")) {
      ReadRemark(text);
      return absl::OkStatus();
    }
    for (std::string_view other : kOtherCommands) {
      if (absl::EqualsIgnoreCase(command, other)) return absl::OkStatus();
    }
    return Error("unknown command");
  }

  // A remark is free text, so one that is not about a session is no error.
  void ReadRemark(std::string_view text) {
    uint32_t session = 0;
    if (absl::EqualsIgnoreCase(TakeWord(text), "SESSION") &&
        absl::SimpleAtoi(text, &session)) {
      session_ = session;
    }
  }

  absl::Status AddFile(std::string_view text) {
    // The name may have white space, and quotes too if it is in quotes.
    size_t type_begin = text.find_last_of(" \t\"");
    if (type_begin == std::string_view::npos) {
      return Error("a file without a type");
    }
    std::string_view type = text.substr(type_begin + 1);
    std::string_view name =
        absl::StripTrailingAsciiWhitespace(text.substr(0, type_begin + 1));
    if (absl::ConsumePrefix(&name, "\"") && !absl::ConsumeSuffix(&name, "\"")) {
      return Error("a file name without its closing quote");
    }
    if (name.empty()) return Error("a file without a name");
    for (const FileType &known : kFileTypes) {
      if (!absl::EqualsIgnoreCase(type, known.name)) continue;
      sheet_.files.push_back({.name = std::string(name), .kind = known.kind});
      next_sector_ = 0;
      return absl::OkStatus();
    }
    return Error("unknown type of file");
  }

  absl::Status AddTrack(std::string_view text) {
    RETURN_IF_ERROR(EndTrack());
    if (sheet_.files.empty()) return Error("a track before any file");
    uint32_t number = 0;
    if (!absl::SimpleAtoi(TakeWord(text), &number) || number == 0 ||
        number > kMaxTrack) {
      return Error("the track number is not from 1 to 99");
    }
    if (!sheet_.tracks.empty() && number <= sheet_.tracks.back().number) {
      return Error("the tracks are not in order");
    }
    for (const TrackFormat &format : kTrackFormats) {
      if (!absl::EqualsIgnoreCase(text, format.name)) continue;
      sheet_.tracks.push_back({.number = number,
                               .type = format.type,
                               .sector_bytes = format.sector_bytes,
                               .session = session_,
                               .indexes = {}});
      return absl::OkStatus();
    }
    return Error("unknown type of track");
  }

  absl::Status AddIndex(std::string_view text) {
    if (sheet_.tracks.empty()) return Error("an index before any track");
    std::vector<Index> &indexes = sheet_.tracks.back().indexes;
    uint32_t number = 0;
    if (!absl::SimpleAtoi(TakeWord(text), &number) || number > kMaxTrack) {
      return Error("the index number is not from 0 to 99");
    }
    if (!indexes.empty() && number <= indexes.back().number) {
      return Error("the indexes are not in order");
    }
    std::optional<uint64_t> sector = ParseTime(text);
    if (!sector.has_value()) return Error("the time is not mm:ss:ff");
    if (*sector < next_sector_) return Error("the time goes backwards");
    next_sector_ = *sector;
    indexes.push_back({.number = number,
                       .file = static_cast<uint32_t>(sheet_.files.size() - 1),
                       .sector = *sector});
    return absl::OkStatus();
  }

  absl::Status SetGap(std::string_view text, uint64_t Track::*gap) {
    if (sheet_.tracks.empty()) return Error("a gap before any track");
    std::optional<uint64_t> sectors = ParseTime(text);
    if (!sectors.has_value()) return Error("the time is not mm:ss:ff");
    uint64_t &place = sheet_.tracks.back().*gap;
    if (place != 0) return Error("a gap for the 2nd time");
    place = *sectors;
    return absl::OkStatus();
  }

  // Checks the track that the next one, or the end of the sheet, completes.
  absl::Status EndTrack() const {
    if (sheet_.tracks.empty()) return absl::OkStatus();
    for (const Index &index : sheet_.tracks.back().indexes) {
      if (index.number == 1) return absl::OkStatus();
    }
    return Error("the track before has no index 1");
  }

  CdSheet sheet_;
  size_t line_ = 1;
  // Of the tracks to come.
  uint32_t session_ = 1;
  // The last index in the last file, which the next one cannot be before.
  uint64_t next_sector_ = 0;
};

absl::Status AddGdiTrack(const Line &line, CdSheet &sheet) {
  std::string_view text = line.text;
  uint32_t number = 0;
  uint32_t address = 0;
  uint32_t control = 0;
  uint32_t sector_bytes = 0;
  if (!absl::SimpleAtoi(TakeWord(text), &number) ||
      !absl::SimpleAtoi(TakeWord(text), &address) ||
      !absl::SimpleAtoi(TakeWord(text), &control) ||
      !absl::SimpleAtoi(TakeWord(text), &sector_bytes)) {
    return LineError(line.number, "the track does not begin with 4 numbers");
  }
  if (number != sheet.tracks.size() + 1) {
    return LineError(line.number, "the tracks are not in order");
  }
  bool is_audio = control == 0;
  if (!is_audio && control != 4) {
    return LineError(line.number, "the track is neither audio nor data");
  }
  if (sector_bytes != kRawSectorBytes && (is_audio || sector_bytes != 2048)) {
    return LineError(line.number, "unknown size of sector");
  }

  size_t offset_begin = text.find_last_of(" \t");
  if (offset_begin == std::string_view::npos) {
    return LineError(line.number, "the track has no file name or no offset");
  }
  // No program is known to write another offset, so its unit is not known.
  if (text.substr(offset_begin + 1) != "0") {
    return LineError(line.number, "the offset in the file is not 0");
  }
  std::string_view name =
      absl::StripTrailingAsciiWhitespace(text.substr(0, offset_begin));
  if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
    name = name.substr(1, name.size() - 2);
  }
  if (name.empty()) return LineError(line.number, "a file without a name");

  sheet.tracks.push_back(
      {.number = number,
       .type = is_audio ? TrackType::kAudio : TrackType::kData,
       .sector_bytes = sector_bytes,
       .address = address,
       .indexes = {
           {.number = 1, .file = static_cast<uint32_t>(sheet.files.size())}}});
  sheet.files.push_back({.name = std::string(name)});
  return absl::OkStatus();
}

// The keys and values of a section, and the sections: names in lower case.
using Section = absl::btree_map<std::string, std::string>;
using Sections = absl::btree_map<std::string, Section>;

absl::StatusOr<Sections> ParseSections(std::string_view text) {
  Sections sections;
  Section *section = nullptr;
  for (const Line &line : LinesOf(text)) {
    std::string_view name = line.text;
    if (absl::ConsumePrefix(&name, "[") && absl::ConsumeSuffix(&name, "]")) {
      auto [place, is_new] = sections.try_emplace(absl::AsciiStrToLower(name));
      if (!is_new) return LineError(line.number, "a section for the 2nd time");
      section = &place->second;
      continue;
    }
    std::pair<std::string_view, std::string_view> parts =
        absl::StrSplit(line.text, absl::MaxSplits('=', 1));
    if (section == nullptr || !absl::StrContains(line.text, '=')) {
      return LineError(line.number, "neither a section nor a value in one");
    }
    std::string key =
        absl::AsciiStrToLower(absl::StripTrailingAsciiWhitespace(parts.first));
    std::string value(absl::StripLeadingAsciiWhitespace(parts.second));
    if (!section->try_emplace(std::move(key), std::move(value)).second) {
      return LineError(line.number, "a value for the 2nd time");
    }
  }
  return sections;
}

// A number, in hexadecimal if it begins with 0x.
absl::StatusOr<int64_t> NumberOf(const Section &section, std::string_view key) {
  auto place = section.find(key);
  if (place == section.end()) {
    return absl::InvalidArgumentError(absl::StrCat("a section has no ", key));
  }
  std::string_view text = place->second;
  int64_t number = 0;
  bool is_number = absl::StartsWithIgnoreCase(text, "0x")
                       ? absl::SimpleHexAtoi(text, &number)
                       : absl::SimpleAtoi(text, &number);
  if (!is_number) {
    return absl::InvalidArgumentError(
        absl::StrCat("the ", key, " of a section is not a number"));
  }
  return number;
}

absl::StatusOr<uint64_t> SectorOf(const Section &section,
                                  std::string_view key) {
  ASSIGN_OR_RETURN(int64_t sector, NumberOf(section, key));
  if (sector < 0) {
    return absl::InvalidArgumentError(
        absl::StrCat("the ", key, " of a track is before the image"));
  }
  return static_cast<uint64_t>(sector);
}

// Adds to `track`, which has what the table of contents says, what the section
// that some versions of CloneCD write for a track says.
absl::Status AddCcdTrackSection(const Section &section, Track &track) {
  ASSIGN_OR_RETURN(int64_t mode, NumberOf(section, "mode"));
  bool is_audio = track.type == TrackType::kAudio;
  if (mode < 0 || mode > 2 || is_audio != (mode == 0)) {
    return absl::InvalidArgumentError(
        absl::StrCat("the mode of track ", track.number,
                     " is unknown or not that of the table of contents"));
  }
  if (mode == 1) track.type = TrackType::kMode1;
  if (mode == 2) track.type = TrackType::kMode2;

  absl::btree_map<uint32_t, uint64_t> sectors = {
      {1, track.indexes.front().sector}};
  for (const auto &[key, value] : section) {
    std::string_view name = key;
    if (!absl::ConsumePrefix(&name, "index ")) continue;
    uint32_t number = 0;
    if (!absl::SimpleAtoi(name, &number) || number > kMaxTrack) {
      return absl::InvalidArgumentError("an index is not from 0 to 99");
    }
    ASSIGN_OR_RETURN(uint64_t sector, SectorOf(section, key));
    if (!sectors.try_emplace(number, sector).second &&
        sectors.at(number) != sector) {
      return absl::InvalidArgumentError(
          absl::StrCat("track ", track.number, " starts at two places"));
    }
  }
  track.indexes.clear();
  for (const auto &[number, sector] : sectors) {
    if (!track.indexes.empty() && sector < track.indexes.back().sector) {
      return absl::InvalidArgumentError(absl::StrCat(
          "the indexes of track ", track.number, " are not in order"));
    }
    track.indexes.push_back({.number = number, .sector = sector});
  }
  return absl::OkStatus();
}

// The track that an entry of the table of contents is about, if it is about
// one: entries with another ADR or point have times, or the ends of the disc.
absl::StatusOr<std::optional<Track>> CcdTrackOf(const Section &entry) {
  ASSIGN_OR_RETURN(int64_t point, NumberOf(entry, "point"));
  ASSIGN_OR_RETURN(int64_t adr, NumberOf(entry, "adr"));
  if (adr != 1 || point < 1 || point > kMaxTrack) return std::nullopt;
  ASSIGN_OR_RETURN(int64_t control, NumberOf(entry, "control"));
  ASSIGN_OR_RETURN(uint64_t sector, SectorOf(entry, "plba"));
  // The bit of the control field that says data (ECMA-130, section 22.3.1).
  bool is_data = (control & 4) != 0;
  return Track{.number = static_cast<uint32_t>(point),
               .type = is_data ? TrackType::kData : TrackType::kAudio,
               .sector_bytes = kRawSectorBytes,
               .indexes = {{.number = 1, .sector = sector}}};
}

}  // namespace

absl::StatusOr<CdSheet> ParseCue(std::string_view text) {
  return CueParser().Parse(text);
}

absl::StatusOr<CdSheet> ParseGdi(std::string_view text) {
  std::vector<Line> lines = LinesOf(text);
  uint32_t count = 0;
  if (lines.empty() || !absl::SimpleAtoi(lines[0].text, &count) || count == 0) {
    return LineError(1, "not a number of tracks");
  }
  if (lines.size() - 1 != count) {
    return LineError(lines.back().number,
                     "not as many tracks as the first line says");
  }
  CdSheet sheet;
  for (size_t i = 1; i < lines.size(); ++i) {
    RETURN_IF_ERROR(AddGdiTrack(lines[i], sheet));
  }
  return sheet;
}

absl::StatusOr<CdSheet> ParseCcd(std::string_view text,
                                 std::string_view image_name) {
  ASSIGN_OR_RETURN(Sections sections, ParseSections(text));
  if (!sections.contains("clonecd") || !sections.contains("disc")) {
    return absl::InvalidArgumentError("not a CloneCD control file");
  }
  ASSIGN_OR_RETURN(int64_t sessions, NumberOf(sections["disc"], "sessions"));
  if (sessions != 1) {
    return absl::UnimplementedError(
        absl::StrCat("a CloneCD image with ", sessions, " sessions"));
  }

  ASSIGN_OR_RETURN(int64_t toc_entries,
                   NumberOf(sections["disc"], "tocentries"));

  absl::btree_map<uint32_t, Track> tracks;
  int64_t entries = 0;
  int64_t track_sections = 0;
  for (const auto &[name, section] : sections) {
    if (absl::StartsWith(name, "track ")) ++track_sections;
    if (!absl::StartsWith(name, "entry ")) continue;
    ++entries;
    ASSIGN_OR_RETURN(std::optional<Track> track, CcdTrackOf(section));
    if (!track.has_value()) continue;
    uint32_t number = track->number;
    if (!tracks.try_emplace(number, *std::move(track)).second) {
      return absl::InvalidArgumentError(
          absl::StrCat("two entries for track ", number));
    }
  }
  if (tracks.empty()) return absl::InvalidArgumentError("no tracks");
  if (entries != toc_entries ||
      tracks.rbegin()->first - tracks.begin()->first + 1 != tracks.size()) {
    return absl::InvalidArgumentError(
        "entries of the table of contents are missing");
  }

  CdSheet sheet;
  sheet.files.push_back({.name = std::string(image_name)});
  for (auto &[number, track] : tracks) {
    auto section = sections.find(absl::StrCat("track ", number));
    if (section != sections.end()) {
      RETURN_IF_ERROR(AddCcdTrackSection(section->second, track));
      --track_sections;
    }
    if (!sheet.tracks.empty() &&
        track.indexes.front().sector <
            sheet.tracks.back().indexes.back().sector) {
      return absl::InvalidArgumentError(
          absl::StrCat("track ", number, " is before the one before it"));
    }
    sheet.tracks.push_back(std::move(track));
  }
  if (track_sections != 0) {
    return absl::InvalidArgumentError(
        "a section for a track that is not in the table of contents");
  }
  return sheet;
}

std::vector<CueField> ReadCueFields(std::string_view text) {
  std::vector<CueField> fields;
  uint32_t track = 0;
  for (const Line &line : LinesOf(text)) {
    std::string_view value = line.text;
    std::string name = absl::AsciiStrToUpper(TakeWord(value));
    if (name == "TRACK") {
      uint32_t number = 0;
      if (absl::SimpleAtoi(TakeWord(value), &number)) track = number;
      continue;
    }
    if (name == "REM") {
      // Any other remark is free text.
      std::string_view word = TakeWord(value);
      if (!absl::c_all_of(word, [](char c) {
            return absl::ascii_isupper(static_cast<unsigned char>(c)) ||
                   absl::ascii_isdigit(static_cast<unsigned char>(c)) ||
                   c == '_';
          })) {
        continue;
      }
      name = word;
    } else if (!absl::c_linear_search(kOtherCommands, name)) {
      continue;
    }
    // The value may have quotes of its own.
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
      value = value.substr(1, value.size() - 2);
    }
    if (value.empty()) continue;
    fields.push_back(
        {.track = track, .name = std::move(name), .value = std::string(value)});
  }
  return fields;
}

}  // namespace refold
