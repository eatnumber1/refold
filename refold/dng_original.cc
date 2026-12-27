// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/dng_original.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/deflate_pack.h"
#include "refold/deflate_run.h"
#include "refold/file_bytes.h"

namespace refold {
namespace {

constexpr uint64_t kBlockBytes = 65'536;
constexpr uint64_t kNumberBytes = 4;
constexpr uint64_t kZlibHeader = 2;
constexpr uint64_t kZlibCheck = 4;

uint32_t BigEndian(std::span<const uint8_t> bytes) {
  uint32_t number = 0;
  for (uint8_t byte : bytes.first(kNumberBytes)) number = number << 8 | byte;
  return number;
}

// Whether they begin a stream of zlib that needs no dictionary.
bool IsZlibHeader(const std::array<uint8_t, kZlibHeader> &bytes) {
  return (bytes[0] & 0x0F) == 8 && (bytes[0] << 8 | bytes[1]) % 31 == 0 &&
         (bytes[1] & 0x20) == 0;
}

}  // namespace

absl::StatusOr<std::optional<uint64_t>> SizeOfDngOriginal(const Bytes &value) {
  if (value.size() < kNumberBytes) return std::nullopt;
  std::array<uint8_t, kNumberBytes> bytes = {};
  RETURN_IF_ERROR(value.ReadAt(0, bytes));
  uint64_t size = BigEndian(bytes);
  uint64_t blocks = (size + kBlockBytes - 1) / kBlockBytes;
  // The size, and where each block begins and the last one ends.
  if (size == 0 || value.size() < (blocks + 2) * kNumberBytes) {
    return std::nullopt;
  }
  return size;
}

absl::StatusOr<std::optional<DngOriginal>> UnpackDngOriginal(
    const std::shared_ptr<const Bytes> &value,
    const bedrock::FileDescriptor &contents,
    const bedrock::FileDescriptor &record) {
  ASSIGN_OR_RETURN(std::optional<uint64_t> size, SizeOfDngOriginal(*value));
  if (!size.has_value()) return std::nullopt;
  DngOriginal original = {.blocks = {}, .size = *size};
  uint64_t blocks = (*size + kBlockBytes - 1) / kBlockBytes;
  std::vector<uint8_t> places((blocks + 1) * kNumberBytes);
  RETURN_IF_ERROR(value->ReadAt(kNumberBytes, places));

  DeflatePackWriter writer(record);
  for (uint64_t i = 0; i < blocks; ++i) {
    std::span<const uint8_t> place =
        std::span(places).subspan(i * kNumberBytes);
    uint64_t begin = BigEndian(place);
    uint64_t end = BigEndian(place.subspan(kNumberBytes));
    if (end > value->size() || begin + kZlibHeader + kZlibCheck > end) {
      return std::nullopt;
    }
    std::array<uint8_t, kZlibHeader> header = {};
    RETURN_IF_ERROR(value->ReadAt(begin, header));
    if (!IsZlibHeader(header)) return std::nullopt;
    begin += kZlibHeader;
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed,
                     Slice(value, begin, end - kZlibCheck - begin));

    uint64_t offset = i * kBlockBytes;
    uint64_t left = std::min(kBlockBytes, *size - offset);
    uint64_t packed_size = 0;
    std::vector<DeflateRun> runs;
    bool is_too_long = false;
    absl::StatusOr<SplitStream> stream = SplitDeflate(
        *packed,
        [&](DeflateRun run, std::span<const uint8_t> unpacked) -> absl::Status {
          is_too_long = unpacked.size() > left;
          // Any error ends it.
          if (is_too_long) return absl::CancelledError();
          RETURN_IF_ERROR(WriteBytes(contents, offset, unpacked));
          offset += unpacked.size();
          left -= unpacked.size();
          packed_size += run.packed_size;
          runs.push_back(std::move(run));
          return absl::OkStatus();
        });
    if (is_too_long) return std::nullopt;
    RETURN_IF_ERROR(stream.status());
    if (!stream->rest.ok() || left != 0) return std::nullopt;
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> so_far, BorrowFile(contents));
    RETURN_IF_ERROR(writer.Add(*packed, runs, *so_far, i * kBlockBytes));
    original.blocks.push_back({.offset = begin, .size = packed_size});
  }
  RETURN_IF_ERROR(writer.Finish().status());
  return original;
}

}  // namespace refold
