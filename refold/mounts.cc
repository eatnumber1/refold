// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/mounts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace refold {

absl::StatusOr<absl::flat_hash_map<uint64_t, Mount>> ParseMountinfo(
    std::string_view mountinfo) {
  // 36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root
  // rw,errors=continue The fields after the options are any number, until the
  // "-".
  constexpr size_t kDevice = 2;
  constexpr size_t kOptions = 5;
  constexpr ptrdiff_t kAfterDash = 4;
  absl::flat_hash_map<uint64_t, Mount> mounts;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipEmpty())) {
    // Not SkipEmpty: a source may be empty.
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    auto dash = fields.size() > kOptions
                    ? std::find(std::next(fields.begin(), kOptions + 1),
                                fields.end(), "-")
                    : fields.end();
    uint64_t id = 0;
    Mount mount;
    if (std::distance(dash, fields.end()) < kAfterDash ||
        !absl::SimpleAtoi(fields[0], &id)) {
      return absl::InvalidArgumentError(
          absl::StrCat("Not a line of a mountinfo: ", line));
    }
    std::pair<std::string_view, std::string_view> device =
        absl::StrSplit(fields[kDevice], absl::MaxSplits(':', 1));
    if (!absl::SimpleAtoi(device.first, &mount.major) ||
        !absl::SimpleAtoi(device.second, &mount.minor)) {
      return absl::InvalidArgumentError(
          absl::StrCat("Not a line of a mountinfo: ", line));
    }
    mount.type = std::string(*std::next(dash));
    // Some file systems do not escape the spaces in their options.
    mount.options = absl::StrCat(
        fields[kOptions], ",",
        absl::StrJoin(std::next(dash, kAfterDash - 1), fields.end(), " "));
    mounts.insert_or_assign(id, std::move(mount));
  }
  return mounts;
}

}  // namespace refold
