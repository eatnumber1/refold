// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The CDs that make_disc made for the tests, from the sheets in discs/
// (BUILD.bazel).
#ifndef REFOLD_TESTONLY_FAKE_DISC_H_
#define REFOLD_TESTONLY_FAKE_DISC_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/chd_track.h"

namespace refold {

inline constexpr std::string_view kFakeDiscs[] = {"full", "gapless", "gaps",
                                                  "hidden_track", "mixed"};

struct FakeDisc {
  std::string sheet_path;
  std::string sheet;
  std::vector<ChdTrack> tracks;
  // The bytes of the sheet's files, one after the other.
  std::vector<uint8_t> image;
  // Empty but for a CloneCD image.
  std::vector<uint8_t> subchannel;
};

absl::StatusOr<FakeDisc> LoadDisc(std::string_view name);

// The one GD-ROM, with a GDI.
absl::StatusOr<FakeDisc> LoadGdDisc();

// The one CloneCD image.
absl::StatusOr<FakeDisc> LoadCloneCdDisc();

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_DISC_H_
