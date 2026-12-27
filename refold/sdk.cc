// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sdk.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "lzma_sdk/7zCrc.h"
#include "lzma_sdk/7zTypes.h"

namespace refold {
namespace {

constexpr ISzAlloc kAllocator = {
    .Alloc = [](ISzAllocPtr, size_t size) { return std::malloc(size); },
    .Free = [](ISzAllocPtr, void *address) { std::free(address); },
};

}  // namespace

const ISzAlloc *absl_nonnull SdkAllocator() { return &kAllocator; }

absl::Status SdkStatus(SRes code, std::string_view operation) {
  switch (code) {
    case SZ_OK:
      return absl::OkStatus();
    case SZ_ERROR_MEM:
      return absl::ResourceExhaustedError(
          absl::StrCat(operation, ": not enough memory"));
    case SZ_ERROR_UNSUPPORTED:
      return absl::UnimplementedError(absl::StrCat(
          operation, ": a method or feature that is not supported"));
    case SZ_ERROR_NO_ARCHIVE:
      return absl::InvalidArgumentError(
          absl::StrCat(operation, ": not a 7z archive"));
    case SZ_ERROR_CRC:
      return absl::DataLossError(absl::StrCat(operation, ": wrong CRC-32"));
    case SZ_ERROR_INPUT_EOF:
      return absl::DataLossError(
          absl::StrCat(operation, ": the data ends too early"));
    default:
      return absl::DataLossError(absl::StrCat(
          operation, ": damaged data (LZMA SDK error ", code, ")"));
  }
}

Crc32::Crc32() : state_(CRC_INIT_VAL) {
  // The SDK computes its table at the first use.
  [[maybe_unused]] static const bool table_made = [] {
    CrcGenerateTable();
    return true;
  }();
}

void Crc32::Update(std::span<const uint8_t> data) {
  state_ = CrcUpdate(state_, data.data(), data.size());
}

uint32_t Crc32::value() const { return CRC_GET_DIGEST(state_); }

Sha1::Sha1() { Sha1_Init(&state_); }

void Sha1::Update(std::span<const uint8_t> data) {
  Sha1_Update(&state_, data.data(), data.size());
}

Sha1Digest Sha1::Finish() {
  Sha1Digest digest;
  Sha1_Final(&state_, digest.data());
  return digest;
}

Sha1Digest Sha1Of(std::span<const uint8_t> data) {
  Sha1 sha1;
  sha1.Update(data);
  return sha1.Finish();
}

Sha256Digest Sha256Of(std::span<const uint8_t> data) {
  CSha256 state;
  Sha256_Init(&state);
  Sha256_Update(&state, data.data(), data.size());
  Sha256Digest digest;
  Sha256_Final(&state, digest.data());
  return digest;
}

}  // namespace refold
