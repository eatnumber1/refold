// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/memory_limit.h"

#include <sys/sysinfo.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/whole_file.h"

namespace refold {
namespace {

// The path of this process's group. The whole tree's if it has none, or if this
// cannot be known.
std::string GroupOf(std::string_view root) {
  absl::StatusOr<std::string> groups =
      bedrock::ReadFileToString(absl::StrCat(root, "/proc/self/cgroup"));
  bedrock::LogIfFailed(groups, "a limit on the memory of this process");
  std::string text = groups.value_or("");
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::ConsumePrefix(&line, "0::")) {
      return std::string(absl::StripSuffix(line, "/"));
    }
  }
  return "";
}

}  // namespace

uint64_t MemoryLimit(std::string_view root) {
  uint64_t limit =
      static_cast<uint64_t>(get_phys_pages()) * bedrock::syscalls::page_size();
  std::string group = GroupOf(root);
  while (true) {
    // The root group has no such file, and "max" stands for no limit.
    absl::StatusOr<std::string> text = bedrock::ReadFileToString(
        absl::StrCat(root, "/sys/fs/cgroup", group, "/memory.max"));
    uint64_t of_group = 0;
    if (text.ok() && absl::SimpleAtoi(*text, &of_group)) {
      limit = std::min(limit, of_group);
    }
    if (group.empty()) return limit;
    group.resize(group.rfind('/') == std::string::npos ? 0 : group.rfind('/'));
  }
}

}  // namespace refold
