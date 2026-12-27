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

}  // namespace refold
