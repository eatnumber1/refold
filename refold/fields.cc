// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/fields.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"

namespace refold {

uint64_t Fields::Variable() {
  uint64_t value = 0;
  for (unsigned shift = 0; shift < 64; shift += 7) {
    uint8_t byte = U8();
    value |= uint64_t{byte & 0x7FU} << shift;
    if (byte < 0x80) return value;
  }
  // No number is longer.
  is_short_ = true;
  return value;
}

absl::StatusOr<std::vector<uint8_t>> ReadAt(const Bytes &file, uint64_t offset,
                                            uint64_t size) {
  RETURN_IF_ERROR(CheckRange(file.size(), offset, size));
  std::vector<uint8_t> bytes(size);
  RETURN_IF_ERROR(file.ReadAt(offset, bytes));
  return bytes;
}

absl::StatusOr<std::vector<uint8_t>> ReadAt(const bedrock::FileDescriptor &file,
                                            uint64_t offset, uint64_t size) {
  std::vector<uint8_t> bytes(size);
  FileSource source(file, offset, size);
  RETURN_IF_ERROR(ReadUpTo(source, bytes).status());
  return bytes;
}

}  // namespace refold
