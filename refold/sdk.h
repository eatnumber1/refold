// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What every caller of the LZMA SDK's C code needs: its allocator, its error
// codes as statuses, and its CRC-32.
#ifndef REFOLD_SDK_H_
#define REFOLD_SDK_H_

#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "lzma_sdk/7zTypes.h"

namespace refold {

// malloc and free, as the SDK takes them.
const ISzAlloc *absl_nonnull SdkAllocator();

// The status of the SDK's result `code` of `operation`: kUnimplemented for
// what the SDK does not support, kDataLoss for damaged data.
absl::Status SdkStatus(SRes code, std::string_view operation);

// The CRC-32 of 7z and zip, over data that comes in pieces.
class Crc32 {
 public:
  Crc32();
  void Update(std::span<const uint8_t> data);
  uint32_t value() const;

 private:
  uint32_t state_;
};

}  // namespace refold

#endif  // REFOLD_SDK_H_
