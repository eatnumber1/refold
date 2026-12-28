// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_set.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/wave_file.h"

namespace refold {
namespace {

using TrackType = CdSheet::TrackType;

// Where a raw data sector has its mode.
constexpr uint64_t kModeAt = 15;

// Of audio files, the lossless ones first.
constexpr std::string_view kAudioExtensions[] = {
    ".wav", ".aif", ".aiff", ".ape", ".flac", ".wv", ".tta", ".mp3", ".ogg"};

// The pieces that are in the CHD, one after the other.
class ImageSource : public ByteSource {
 public:
  ImageSource(const DiscPlan &plan, DiscFiles files) {
    for (size_t i = 0; i < files.size(); ++i) {
      uint64_t offset = 0;
      for (const DiscPiece &piece : plan.files[i]) {
        if (piece.in_chd) {
          parts_.emplace_back(*files[i], offset, piece.size);
        }
        offset += piece.size;
      }
    }
  }

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (out.empty()) return 0;
    while (!parts_.empty()) {
      ASSIGN_OR_RETURN(size_t count, parts_.front().Read(out));
      if (count != 0) return count;
      parts_.pop_front();
    }
    return 0;
  }

 private:
  std::deque<BytesSource> parts_;
};

// The mode is only a name in the CHD: a sector comes back the same whatever it
// says. So one that is damaged or not there is taken for the most common mode.
absl::StatusOr<TrackType> ReadMode(const Bytes &file, uint64_t sector) {
  if (sector >= file.size() / kChdSectorBytes) return TrackType::kMode1;
  std::array<uint8_t, 1> mode;
  RETURN_IF_ERROR(file.ReadAt(sector * kChdSectorBytes + kModeAt, mode));
  return mode[0] == 2 ? TrackType::kMode2 : TrackType::kMode1;
}

// The size of every sector that the tracks of a file have, or 0 if they differ.
uint32_t SectorBytesOf(const CdSheet &sheet, size_t file) {
  std::optional<uint32_t> found;
  for (const CdSheet::Track &track : sheet.tracks) {
    if (absl::c_none_of(track.indexes, [&](const CdSheet::Index &index) {
          return index.file == file;
        })) {
      continue;
    }
    if (found.value_or(track.sector_bytes) != track.sector_bytes) return 0;
    found = track.sector_bytes;
  }
  return found.value_or(0);
}

// The stretch of a file that is whole sectors, or an empty one.
absl::StatusOr<WaveSamples> SectorsOf(const CdSheet &sheet, size_t number,
                                      const Bytes &file) {
  WaveSamples sectors = {.offset = 0, .size = file.size()};
  if (sheet.files[number].kind == CdSheet::FileKind::kAudioFile) {
    ASSIGN_OR_RETURN(std::optional<WaveSamples> samples, FindCdSamples(file));
    sectors = samples.value_or(WaveSamples{});
  }
  uint32_t sector_bytes = SectorBytesOf(sheet, number);
  if (sector_bytes != 0) sectors.size -= sectors.size % sector_bytes;
  return sectors;
}

// Takes out of the sheet the files without `sectors`, and what it says of
// places past the end of the others. A track of which something is left, if
// only its gap, stays.
void KeepSectors(std::span<const WaveSamples> sectors, CdSheet &sheet) {
  std::vector<uint32_t> numbers;
  // How many sectors each file has. If they are of two sizes that is not known
  // here: ChdTracksOf refuses a place past the end.
  std::vector<uint64_t> counts;
  std::vector<CdSheet::File> kept;
  for (size_t i = 0; i < sectors.size(); ++i) {
    numbers.push_back(static_cast<uint32_t>(kept.size()));
    uint32_t sector_bytes = SectorBytesOf(sheet, i);
    counts.push_back(sectors[i].size == 0 ? 0
                     : sector_bytes == 0  ? std::numeric_limits<uint64_t>::max()
                                          : sectors[i].size / sector_bytes);
    if (sectors[i].size == 0) continue;
    kept.push_back(sheet.files[i]);
    if (kept.back().kind == CdSheet::FileKind::kAudioFile) {
      // The samples are little-endian too.
      kept.back().kind = CdSheet::FileKind::kBinary;
    }
  }
  for (CdSheet::Track &track : sheet.tracks) {
    std::erase_if(track.indexes, [&](const CdSheet::Index &index) {
      return index.sector >= counts[index.file];
    });
    for (CdSheet::Index &index : track.indexes) {
      index.file = numbers[index.file];
    }
  }
  std::erase_if(sheet.tracks, [](const CdSheet::Track &track) {
    return track.indexes.empty();
  });
  for (CdSheet::Track &track : sheet.tracks) {
    if (absl::c_none_of(track.indexes, [](const CdSheet::Index &index) {
          return index.number == 1;
        })) {
      track.indexes.back().number = 1;
    }
  }
  sheet.files = std::move(kept);
}

std::string_view BaseName(std::string_view path) {
  // npos + 1 is 0.
  return path.substr(path.find_last_of("/\\") + 1);
}

}  // namespace

absl::StatusOr<DiscSheet> ParseDiscSheet(std::string_view name,
                                         std::string_view text) {
  DiscSheet disc;
  if (absl::EndsWithIgnoreCase(name, ".cue")) {
    ASSIGN_OR_RETURN(disc.sheet, ParseCue(text));
    return disc;
  }
  if (absl::EndsWithIgnoreCase(name, ".gdi")) {
    ASSIGN_OR_RETURN(disc.sheet, ParseGdi(text));
    return disc;
  }
  if (absl::EndsWithIgnoreCase(name, ".ccd")) {
    std::string_view stem = name.substr(0, name.size() - 4);
    ASSIGN_OR_RETURN(disc.sheet, ParseCcd(text, absl::StrCat(stem, ".img")));
    disc.subchannel_name = absl::StrCat(stem, ".sub");
    return disc;
  }
  return absl::InvalidArgumentError("not a .cue, .gdi or .ccd file");
}

absl::StatusOr<std::optional<size_t>> FindDiscFile(
    std::string_view wanted, std::span<const std::string> names) {
  std::string_view base = BaseName(wanted);
  for (std::string_view exact : {wanted, base}) {
    auto same = absl::c_find(names, exact);
    if (same != names.end()) return static_cast<size_t>(same - names.begin());
  }
  auto is_like = [&](std::string_view name) {
    return absl::EqualsIgnoreCase(name, base);
  };
  auto count = absl::c_count_if(names, is_like);
  if (count == 0) return std::nullopt;
  if (count > 1) {
    return absl::InvalidArgumentError(
        "a name in the sheet could be one of several files");
  }
  return static_cast<size_t>(absl::c_find_if(names, is_like) - names.begin());
}

absl::StatusOr<std::vector<std::optional<size_t>>> FindDiscFiles(
    const CdSheet &sheet, std::span<const std::string> names) {
  std::vector<std::optional<size_t>> found;
  absl::flat_hash_map<size_t, std::string_view> wanted;
  for (const CdSheet::File &file : sheet.files) {
    ASSIGN_OR_RETURN(std::optional<size_t> place,
                     FindDiscFile(file.name, names));
    found.push_back(place);
    if (place.has_value() &&
        wanted.try_emplace(*place, file.name).first->second != file.name) {
      return absl::InvalidArgumentError(
          "two names in the sheet are of the same file");
    }
  }
  return found;
}

std::vector<std::optional<size_t>> FindOtherForms(
    const CdSheet &sheet, std::span<const std::optional<size_t>> found,
    std::span<const std::string> names) {
  std::vector<std::optional<size_t>> forms(found.size());
  // Whose each one is, and which ones two tracks could have.
  absl::flat_hash_map<size_t, std::string_view> taken;
  absl::flat_hash_set<size_t> unclear;
  for (size_t i = 0; i < found.size(); ++i) {
    const CdSheet::File &file = sheet.files[i];
    if (found[i].has_value() || file.kind != CdSheet::FileKind::kAudioFile) {
      continue;
    }
    std::string_view stem = BaseName(file.name);
    for (std::string_view extension : kAudioExtensions) {
      if (absl::EndsWithIgnoreCase(stem, extension)) {
        stem.remove_suffix(extension.size());
        break;
      }
    }
    for (std::string_view extension : kAudioExtensions) {
      absl::StatusOr<std::optional<size_t>> place =
          FindDiscFile(absl::StrCat(stem, extension), names);
      if (!place.ok()) {
        // It could be one of several, so it is none of them, and the file of
        // the sheet is missing.
        bedrock::LogIfFailed(place, "A track of a disc has no file");
        break;
      }
      if (!place->has_value() || absl::c_linear_search(found, *place)) continue;
      forms[i] = *place;
      if (taken.try_emplace(**place, file.name).first->second != file.name) {
        unclear.insert(**place);
      }
      break;
    }
  }
  for (std::optional<size_t> &form : forms) {
    if (form.has_value() && unclear.contains(*form)) form.reset();
  }
  return forms;
}

absl::StatusOr<DiscPlan> PlanDisc(CdSheet sheet, DiscFiles files) {
  if (files.size() != sheet.files.size()) {
    return absl::InvalidArgumentError("not all files of the sheet");
  }
  for (CdSheet::Track &track : sheet.tracks) {
    if (track.type != TrackType::kData || track.address.has_value()) continue;
    const CdSheet::Index &start = track.indexes.front();
    if (files[start.file] == nullptr) continue;
    ASSIGN_OR_RETURN(track.type, ReadMode(*files[start.file], start.sector));
  }

  DiscPlan plan;
  std::vector<WaveSamples> sectors;
  std::vector<uint64_t> sizes;
  uint64_t image_bytes = 0;
  for (size_t i = 0; i < files.size(); ++i) {
    std::vector<DiscPiece> &pieces = plan.files.emplace_back();
    WaveSamples &own = sectors.emplace_back();
    if (files[i] == nullptr) continue;
    ASSIGN_OR_RETURN(own, SectorsOf(sheet, i, *files[i]));
    auto add = [&](DiscPiece piece) {
      if (piece.size != 0) pieces.push_back(piece);
    };
    uint64_t end = own.offset + own.size;
    add({.size = own.offset});
    add({.in_chd = true, .offset = image_bytes, .size = own.size});
    add({.offset = end, .size = files[i]->size() - end});
    image_bytes += own.size;
    if (own.size != 0) sizes.push_back(own.size);
  }
  KeepSectors(sectors, sheet);
  if (sheet.tracks.empty()) {
    return absl::UnimplementedError("no file of the sheet has sectors");
  }
  ASSIGN_OR_RETURN(plan.tracks, ChdTracksOf(sheet, sizes));
  return plan;
}

absl::StatusOr<uint64_t> WriteDisc(const DiscPlan &plan, DiscFiles files,
                                   const bedrock::FileDescriptor &out) {
  ImageSource image(plan, files);
  return WriteChd(plan.tracks, image, /*subchannel=*/nullptr, out);
}

}  // namespace refold
