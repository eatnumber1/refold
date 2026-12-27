// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What every caller of the LZMA SDK's C code needs: its allocator, its error
// codes as statuses, and its checksums.
#ifndef REFOLD_SDK_H_
#define REFOLD_SDK_H_

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Sha1.h"
#include "lzma_sdk/Sha256.h"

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

using Sha1Digest = std::array<uint8_t, SHA1_DIGEST_SIZE>;
using Sha256Digest = std::array<uint8_t, SHA256_DIGEST_SIZE>;

// The SHA-1 of data that comes in pieces.
class Sha1 {
 public:
  Sha1();
  void Update(std::span<const uint8_t> data);
  Sha1Digest Finish();

 private:
  CSha1 state_;
};

Sha1Digest Sha1Of(std::span<const uint8_t> data);
Sha256Digest Sha256Of(std::span<const uint8_t> data);

}  // namespace refold

#endif  // REFOLD_SDK_H_
