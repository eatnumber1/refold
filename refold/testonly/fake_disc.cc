// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_disc.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"

namespace refold {

namespace {

// A test starts in its runfiles.
constexpr std::string_view kDirectory = "refold/testonly/discs/";

// Appends the content of the file `name` to `out`, and returns its length.
absl::StatusOr<uint64_t> AppendFile(std::string_view name,
                                    std::vector<uint8_t> &out) {
  ASSIGN_OR_RETURN(std::string content,
                   bedrock::ReadFileToString(absl::StrCat(kDirectory, name)));
  std::span<const uint8_t> bytes = bedrock::BlobOf(content);
  out.insert(out.end(), bytes.begin(), bytes.end());
  return bytes.size();
}

absl::StatusOr<FakeDisc> Load(
    std::string_view sheet_name,
    absl::StatusOr<CdSheet> (*absl_nonnull parse)(std::string_view)) {
  FakeDisc disc;
  disc.sheet_path = absl::StrCat(kDirectory, sheet_name);
  ASSIGN_OR_RETURN(disc.sheet, bedrock::ReadFileToString(disc.sheet_path));
  ASSIGN_OR_RETURN(CdSheet sheet, parse(disc.sheet));
  std::vector<uint64_t> sizes;
  for (const CdSheet::File &file : sheet.files) {
    ASSIGN_OR_RETURN(uint64_t size, AppendFile(file.name, disc.image));
    sizes.push_back(size);
  }
  ASSIGN_OR_RETURN(disc.tracks, ChdTracksOf(sheet, sizes));
  return disc;
}

}  // namespace

absl::StatusOr<FakeDisc> LoadDisc(std::string_view name) {
  return Load(absl::StrCat(name, ".cue"), ParseCue);
}

absl::StatusOr<FakeDisc> LoadGdDisc() { return Load("gd.gdi", ParseGdi); }

absl::StatusOr<FakeDisc> LoadCloneCdDisc() {
  FakeDisc disc;
  disc.sheet_path = absl::StrCat(kDirectory, "clone.ccd");
  ASSIGN_OR_RETURN(disc.sheet, bedrock::ReadFileToString(disc.sheet_path));
  ASSIGN_OR_RETURN(CdSheet sheet, ParseCcd(disc.sheet, "clone.img"));
  ASSIGN_OR_RETURN(uint64_t size, AppendFile("clone.img", disc.image));
  ASSIGN_OR_RETURN(disc.tracks, ChdTracksOf(sheet, std::span(&size, 1)));
  RETURN_IF_ERROR(AppendFile("clone.sub", disc.subchannel).status());
  for (ChdTrack &track : disc.tracks) {
    track.subchannel = ChdTrack::Subchannel::kRwRaw;
  }
  return disc;
}

}  // namespace refold
