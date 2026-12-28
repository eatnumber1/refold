// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/slice_chunks.h"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/encoding.h"
#include "refold/h264_nal.h"

namespace refold {

absl::Status DamagedSlices() {
  return absl::DataLossError("A damaged record of video slices");
}

void AppendUnit(std::span<const uint8_t> header,
                std::span<const uint8_t> payload, size_t length_bytes,
                std::vector<uint8_t> &out) {
  std::vector<uint8_t> escaped = EscapeNal(payload);
  size_t size = header.size() + escaped.size();
  for (size_t i = length_bytes; i > 0; --i) {
    out.push_back(static_cast<uint8_t>(size >> (8 * (i - 1))));
  }
  out.insert(out.end(), header.begin(), header.end());
  out.insert(out.end(), escaped.begin(), escaped.end());
}

std::optional<uint32_t> SliceChunkFiles::NumberOf(
    uint32_t unit_type, const std::vector<uint8_t> &payload) {
  std::string text(payload.begin(), payload.end());
  auto place = set_numbers_.find({unit_type, text});
  if (place != set_numbers_.end()) return place->second;
  if (set_numbers_.size() == kMostSliceSets) return std::nullopt;
  AppendShortNumber(sets_record_, unit_type);
  AppendText(sets_record_, text);
  auto number = static_cast<uint32_t>(set_numbers_.size());
  set_numbers_[{unit_type, std::move(text)}] = number;
  return number;
}

std::optional<uint32_t> SliceChunkFiles::Find(
    uint32_t unit_type, const std::vector<uint8_t> &payload) const {
  auto place = set_numbers_.find(
      {unit_type, std::string(payload.begin(), payload.end())});
  if (place == set_numbers_.end()) return std::nullopt;
  return place->second;
}

absl::Status SliceChunkFiles::Add(std::span<const uint8_t> packed,
                                  std::span<const uint8_t> rest,
                                  std::string_view record) {
  if (packed.empty()) return absl::OkStatus();
  RETURN_IF_ERROR(table_.Add(written_.rest, rest.size(), packed, record));
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                       rest_file_, rest.data(), rest.size(),
                                       static_cast<off_t>(written_.rest)));
    written_.rest += count;
    rest = rest.subspan(count);
  }
  return absl::OkStatus();
}

absl::StatusOr<WrittenSlices> SliceChunkFiles::Finish() {
  ASSIGN_OR_RETURN(written_.record, table_.Finish(sets_record_));
  return written_;
}

}  // namespace refold
