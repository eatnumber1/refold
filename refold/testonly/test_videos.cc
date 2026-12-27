// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/test_videos.h"

#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

absl::StatusOr<std::vector<uint8_t>> ReadTestVideo(std::string_view name) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(
                       bedrock::DirFd::kCwd,
                       absl::StrCat("refold/testonly/", name,
                                    absl::StrContains(name, '.') ? "" : ".264"),
                       O_RDONLY));
  std::vector<uint8_t> stream;
  std::vector<uint8_t> buffer(size_t{1} << 16);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::read(file, buffer.data(),
                                                           buffer.size()));
    if (count == 0) return stream;
    std::span<const uint8_t> read = std::span(buffer).first(count);
    stream.insert(stream.end(), read.begin(), read.end());
  }
}

std::vector<std::span<const uint8_t>> UnitsOf(std::span<const uint8_t> stream) {
  constexpr std::array<uint8_t, 3> kStart = {0, 0, 1};
  std::vector<std::span<const uint8_t>> units;
  std::span<const uint8_t> rest = stream;
  bool is_first = true;
  while (true) {
    auto found = std::ranges::search(rest, kStart);
    auto size = static_cast<size_t>(found.begin() - rest.begin());
    std::span<const uint8_t> unit = rest.first(size);
    while (!unit.empty() && unit.back() == 0)
      unit = unit.first(unit.size() - 1);
    if (!is_first) units.push_back(unit);
    if (found.empty()) return units;
    is_first = false;
    rest = rest.subspan(size + kStart.size());
  }
}

}  // namespace refold
