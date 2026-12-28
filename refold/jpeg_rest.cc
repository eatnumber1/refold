// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_rest.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/jpeg_scan.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

// How much of a file is looked at at once.
constexpr uint64_t kLook = uint64_t{1} << 20;
// The most that a chunk of other bytes has.
constexpr size_t kMostOther = size_t{1} << 20;

// Whether a segment with this marker is one that a scan takes.
bool IsForScan(uint8_t marker) {
  return marker == 0xDB || marker == 0xC4 || marker == 0xDD || marker == 0xC0 ||
         marker == 0xC1 || marker == 0xC2;
}

}  // namespace

absl::StatusOr<std::optional<std::vector<uint8_t>>> FindJpegHeaders(
    const Bytes &file, uint64_t &looked,
    absl::FunctionRef<bool(std::span<const uint8_t>)> is_known) {
  while (looked < file.size()) {
    // The end of it is looked at again, unless it is that of the file.
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadPart(file, looked, kLook + kMostJpegHeaders));
    std::span<const uint8_t> block = bytes;
    size_t end = std::min<size_t>(block.size(), kLook);
    for (size_t i = 0; i < end; ++i) {
      if (block[i] != 0xFF || i + 1 == block.size() ||
          !IsForScan(block[i + 1])) {
        continue;
      }
      std::optional<size_t> size = JpegHeadersSize(block.subspan(i));
      if (!size.has_value()) continue;
      std::span<const uint8_t> headers = block.subspan(i, *size);
      if (!is_known(headers)) continue;
      looked += i + *size;
      return std::vector<uint8_t>(headers.begin(), headers.end());
    }
    looked += end;
  }
  return std::nullopt;
}

absl::Status JpegRestWriter::OthersUpTo(uint64_t end) {
  while (given_ < end) {
    ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                     ReadPart(file_, given_, std::min(end - given_, kLook)));
    RETURN_IF_ERROR(Others(bytes));
  }
  return absl::OkStatus();
}

absl::Status JpegRestWriter::Others(std::span<const uint8_t> bytes) {
  given_ += bytes.size();
  while (!bytes.empty()) {
    size_t size = std::min(bytes.size(), kMostOther - others_.size());
    others_.insert(others_.end(), bytes.begin(),
                   bytes.begin() + static_cast<ptrdiff_t>(size));
    bytes = bytes.subspan(size);
    if (others_.size() == kMostOther) RETURN_IF_ERROR(EndOthers());
  }
  return absl::OkStatus();
}

absl::Status JpegRestWriter::EndOthers() {
  if (others_.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(
      table_.Add(rest_.written(), others_.size(), others_, /*record=*/""));
  rest_.Add(others_);
  others_.clear();
  return rest_.Write();
}

absl::Status JpegRestWriter::Add(uint64_t contents_offset,
                                 uint64_t contents_size,
                                 std::span<const uint8_t> packed,
                                 std::string_view record) {
  RETURN_IF_ERROR(EndOthers());
  given_ += packed.size();
  return table_.Add(contents_offset, contents_size, packed, record);
}

absl::Status JpegRestWriter::AddToRest(std::span<const uint8_t> bytes) {
  RETURN_IF_ERROR(EndOthers());
  rest_.Add(bytes);
  return rest_.Write();
}

absl::Status JpegRestWriter::Finish() {
  RETURN_IF_ERROR(OthersUpTo(file_.size()));
  RETURN_IF_ERROR(EndOthers());
  return table_.Finish("").status();
}

}  // namespace refold
