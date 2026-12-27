// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/testonly/memory_bytes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {

uint64_t MemoryBytes::size() const { return content_.size(); }

absl::Status MemoryBytes::ReadAt(uint64_t offset,
                                 std::span<uint8_t> out) const {
  RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
  if (bad_.has_value() && *bad_ >= offset && *bad_ - offset < out.size()) {
    return absl::UnavailableError("a bad byte");
  }
  absl::c_copy(std::string_view(content_).substr(offset, out.size()),
               out.begin());
  return absl::OkStatus();
}

std::shared_ptr<const Bytes> InMemory(std::string_view content) {
  return std::make_shared<MemoryBytes>(std::string(content));
}

absl::StatusOr<std::string> ReadText(const Bytes &bytes, uint64_t offset,
                                     size_t count) {
  std::vector<uint8_t> out(count);
  RETURN_IF_ERROR(bytes.ReadAt(offset, out));
  return std::string(out.begin(), out.end());
}

absl::StatusOr<std::string> ReadAll(const Bytes &bytes) {
  return ReadText(bytes, 0, static_cast<size_t>(bytes.size()));
}

}  // namespace refold
