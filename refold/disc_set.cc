// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_set.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"

namespace refold {
namespace {

using TrackType = CdSheet::TrackType;

// Where a raw data sector has its mode.
constexpr uint64_t kModeAt = 15;

// The files one after the other.
class JoinedSource : public ByteSource {
 public:
  explicit JoinedSource(std::span<const DiscFile> files) : files_(files) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    if (out.empty()) return 0;
    while (true) {
      if (source_.has_value()) {
        ASSIGN_OR_RETURN(size_t count, source_->Read(out));
        if (count != 0) return count;
      }
      if (files_.empty()) return 0;
      source_.emplace(files_[0].file, 0, files_[0].size);
      files_ = files_.subspan(1);
    }
  }

 private:
  // Those that are not begun.
  std::span<const DiscFile> files_;
  std::optional<FileSource> source_;
};

// The mode is only a name in the CHD: a sector comes back the same whatever it
// says. So one that is damaged is taken for the most common mode.
absl::StatusOr<TrackType> ReadMode(const DiscFile &file, uint64_t sector) {
  if (sector >= file.size / kChdSectorBytes) {
    return absl::InvalidArgumentError(
        "a track begins past the end of its file");
  }
  FileSource source(file.file, sector * kChdSectorBytes + kModeAt, 1);
  std::array<uint8_t, 1> mode = {};
  RETURN_IF_ERROR(ReadUpTo(source, mode).status());
  return mode[0] == 2 ? TrackType::kMode2 : TrackType::kMode1;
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

std::optional<size_t> FindDiscFile(std::string_view wanted,
                                   std::span<const std::string> names) {
  std::string_view base = BaseName(wanted);
  for (std::string_view exact : {wanted, base}) {
    auto same = absl::c_find(names, exact);
    if (same != names.end()) return static_cast<size_t>(same - names.begin());
  }
  auto is_like = [&](std::string_view name) {
    return absl::EqualsIgnoreCase(name, base);
  };
  if (absl::c_count_if(names, is_like) != 1) return std::nullopt;
  return static_cast<size_t>(absl::c_find_if(names, is_like) - names.begin());
}

absl::StatusOr<std::vector<size_t>> FindDiscFiles(
    const CdSheet &sheet, std::span<const std::string> names) {
  std::vector<size_t> found;
  absl::flat_hash_map<size_t, std::string_view> wanted;
  for (const CdSheet::File &file : sheet.files) {
    std::optional<size_t> place = FindDiscFile(file.name, names);
    if (!place.has_value()) {
      return absl::NotFoundError(absl::StrCat("file ", found.size() + 1,
                                              " of the sheet is not there"));
    }
    if (wanted.try_emplace(*place, file.name).first->second != file.name) {
      return absl::InvalidArgumentError(
          "two names in the sheet are of the same file");
    }
    found.push_back(*place);
  }
  return found;
}

absl::StatusOr<DiscPlan> PlanDisc(CdSheet sheet,
                                  std::span<const DiscFile> files,
                                  const DiscFile *absl_nullable subchannel) {
  if (files.size() != sheet.files.size()) {
    return absl::InvalidArgumentError("not all files of the sheet");
  }
  for (CdSheet::Track &track : sheet.tracks) {
    if (track.type != TrackType::kData || track.address.has_value()) continue;
    const CdSheet::Index &start = track.indexes.front();
    ASSIGN_OR_RETURN(track.type, ReadMode(files[start.file], start.sector));
  }

  DiscPlan plan;
  std::vector<uint64_t> sizes;
  uint64_t image_bytes = 0;
  for (const DiscFile &file : files) {
    sizes.push_back(file.size);
    plan.ranges.push_back({.offset = image_bytes, .size = file.size});
    image_bytes += file.size;
  }
  ASSIGN_OR_RETURN(plan.tracks, ChdTracksOf(sheet, sizes));
  if (subchannel == nullptr) return plan;

  uint64_t subchannel_bytes = 0;
  for (ChdTrack &track : plan.tracks) {
    track.subchannel = ChdTrack::Subchannel::kRwRaw;
    subchannel_bytes += track.subchannel_bytes();
  }
  if (subchannel->size != subchannel_bytes) {
    return absl::InvalidArgumentError(
        "the subchannel data does not have 96 bytes for each sector");
  }
  plan.ranges.push_back({.is_subchannel = true, .size = subchannel_bytes});
  return plan;
}

absl::StatusOr<uint64_t> WriteDisc(const DiscPlan &plan,
                                   std::span<const DiscFile> files,
                                   const DiscFile *absl_nullable subchannel,
                                   const bedrock::FileDescriptor &out) {
  JoinedSource image(files);
  if (subchannel == nullptr) return WriteChd(plan.tracks, image, nullptr, out);
  FileSource channels(subchannel->file, 0, subchannel->size);
  return WriteChd(plan.tracks, image, &channels, out);
}

absl::Status ReadDiscFile(ChdReader &chd, const DiscRange &range,
                          uint64_t offset, std::span<uint8_t> out) {
  if (offset > range.size || out.size() > range.size - offset) {
    return absl::OutOfRangeError("a read past the end of a file of the disc");
  }
  return range.is_subchannel ? chd.ReadSubchannel(range.offset + offset, out)
                             : chd.Read(range.offset + offset, out);
}

}  // namespace refold
