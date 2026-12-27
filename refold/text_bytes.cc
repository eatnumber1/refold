// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/text_bytes.h"

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {

absl::Status TextBytes::ReadAt(uint64_t offset, std::span<uint8_t> out) const {
  RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
  absl::c_copy(
      bedrock::BlobOf(text_).subspan(static_cast<size_t>(offset), out.size()),
      out.begin());
  return absl::OkStatus();
}

}  // namespace refold
