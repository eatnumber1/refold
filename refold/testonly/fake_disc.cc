// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_disc.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"

namespace refold {

absl::StatusOr<FakeDisc> LoadDisc(std::string_view name) {
  // A test starts in its runfiles.
  constexpr std::string_view kDirectory = "refold/testonly/discs/";
  FakeDisc disc;
  disc.sheet_path = absl::StrCat(kDirectory, name, ".cue");
  ASSIGN_OR_RETURN(disc.sheet, bedrock::ReadFileToString(disc.sheet_path));
  ASSIGN_OR_RETURN(CdSheet sheet, ParseCue(disc.sheet));
  std::vector<uint64_t> sizes;
  for (const CdSheet::File &file : sheet.files) {
    ASSIGN_OR_RETURN(
        std::string content,
        bedrock::ReadFileToString(absl::StrCat(kDirectory, file.name)));
    std::span<const uint8_t> bytes = bedrock::BlobOf(content);
    disc.image.insert(disc.image.end(), bytes.begin(), bytes.end());
    sizes.push_back(content.size());
  }
  ASSIGN_OR_RETURN(disc.tracks, ChdTracksOf(sheet, sizes));
  return disc;
}

}  // namespace refold
