// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reads the headers of archives.
#ifndef REFOLD_FIELDS_H_
#define REFOLD_FIELDS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"

namespace refold {

// Takes little-endian numbers from the front of bytes. Past their end it gives
// zeros, and says so.
class Fields {
 public:
  explicit Fields(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  uint16_t U16() { return static_cast<uint16_t>(Number(2)); }
  uint32_t U32() { return static_cast<uint32_t>(Number(4)); }
  uint64_t U64() { return Number(8); }
  uint8_t U8() { return static_cast<uint8_t>(Number(1)); }
  // A number of seven bits a byte, the lowest first, whose last byte is less
  // than 128: RAR 5 writes them.
  uint64_t Variable();
  std::span<const uint8_t> Take(size_t count) {
    if (count > bytes_.size()) {
      is_short_ = true;
      count = 0;
    }
    std::span<const uint8_t> taken = bytes_.first(count);
    bytes_ = bytes_.subspan(count);
    return taken;
  }

  size_t size() const { return bytes_.size(); }
  bool is_short() const { return is_short_; }

 private:
  uint64_t Number(size_t count) {
    uint64_t value = 0;
    std::span<const uint8_t> bytes = Take(count);
    for (size_t i = bytes.size(); i > 0; --i) value = value << 8 | bytes[i - 1];
    return value;
  }

  std::span<const uint8_t> bytes_;
  bool is_short_ = false;
};

// The `size` bytes from `offset`, an error if the file has not so many.
absl::StatusOr<std::vector<uint8_t>> ReadAt(const Bytes &file, uint64_t offset,
                                            uint64_t size);
absl::StatusOr<std::vector<uint8_t>> ReadAt(const bedrock::FileDescriptor &file,
                                            uint64_t offset, uint64_t size);

}  // namespace refold

#endif  // REFOLD_FIELDS_H_
