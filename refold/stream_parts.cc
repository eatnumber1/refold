// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/stream_parts.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/choice_coder.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"

namespace refold {

uint8_t CodeByte(ChoiceCoder &coder, uint32_t value, uint32_t kind,
                 std::initializer_list<uint32_t> contexts) {
  std::array<uint32_t, ChoiceCoder::kMostContexts> all;
  uint32_t node = 1;
  for (uint32_t i = 8; i > 0; --i) {
    size_t count = 0;
    for (uint32_t context : contexts) all[count++] = context * 256 + node;
    bool bit = coder.Bit((value >> (i - 1) & 1) != 0, kind,
                         std::span(all).first(count));
    node = node * 2 + (bit ? 1 : 0);
  }
  return static_cast<uint8_t>(node);
}

void CodeBytes(ChoiceCoder &coder, std::span<uint8_t> bytes,
               std::span<uint8_t> before, uint32_t kind, uint32_t place) {
  uint32_t last = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    uint32_t here = (place + static_cast<uint32_t>(i)) * 256;
    bytes[i] =
        CodeByte(coder, bytes[i], kind, {here + before[i], here + last, here});
    last = bytes[i];
    before[i] = bytes[i];
  }
}

absl::StatusOr<std::vector<uint8_t>> ReadPart(const Bytes &file,
                                              uint64_t offset, uint64_t most) {
  std::vector<uint8_t> bytes(std::min(file.size() - offset, most));
  RETURN_IF_ERROR(file.ReadAt(offset, bytes));
  return bytes;
}

absl::Status PartWriter::Write() {
  RETURN_IF_ERROR(WriteBytes(file_, written_, waiting_));
  written_ += waiting_.size();
  waiting_.clear();
  return absl::OkStatus();
}

}  // namespace refold
