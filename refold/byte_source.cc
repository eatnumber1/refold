// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/byte_source.h"

#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

ByteSource::~ByteSource() = default;

absl::StatusOr<size_t> ReadUpTo(ByteSource &source, std::span<uint8_t> out) {
  size_t filled = 0;
  while (filled < out.size()) {
    ASSIGN_OR_RETURN(size_t count, source.Read(out.subspan(filled)));
    if (count == 0) break;
    filled += count;
  }
  return filled;
}

absl::StatusOr<size_t> FileSource::Read(std::span<uint8_t> out) {
  size_t want = static_cast<size_t>(std::min<uint64_t>(out.size(), left_));
  if (want == 0) return 0;
  ASSIGN_OR_RETURN(size_t count,
                   bedrock::syscalls::pread(file_, out.data(), want,
                                            static_cast<off_t>(offset_)));
  if (count == 0) {
    return absl::DataLossError(absl::StrCat("The file ends at offset ", offset_,
                                            ", ", left_, " bytes too early"));
  }
  offset_ += count;
  left_ -= count;
  return count;
}

BytesSource::BytesSource(const Bytes &bytes, uint64_t offset, uint64_t size)
    : bytes_(bytes),
      offset_(std::min(offset, bytes.size())),
      left_(std::min(size, bytes.size() - offset_)) {}

absl::StatusOr<size_t> BytesSource::Read(std::span<uint8_t> out) {
  size_t count = static_cast<size_t>(std::min<uint64_t>(out.size(), left_));
  RETURN_IF_ERROR(bytes_.ReadAt(offset_, out.first(count)));
  offset_ += count;
  left_ -= count;
  return count;
}

}  // namespace refold
