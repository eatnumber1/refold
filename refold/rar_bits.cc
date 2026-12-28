// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar_bits.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"

namespace refold {

absl::Status NotPackedByRar() {
  return absl::DataLossError("Not what RAR packs");
}

absl::StatusOr<uint32_t> RarInput::Take(uint32_t count) {
  // It has its error from Skip().
  uint32_t value = 0;
  if (count > 16) {
    ASSIGN_OR_RETURN(value, Take(count - 16));
    count = 16;
  }
  value = value << count | Peek(count);
  RETURN_IF_ERROR(Skip(count));
  return value;
}

RarInput::Bits RarInput::SkipToByte() {
  auto count = static_cast<uint32_t>(bit_count_ % 8);
  uint32_t value = Peek(count);
  bit_count_ -= count;
  return {.value = value, .count = count};
}

absl::Status RarInput::Save(std::string &state) const {
  RETURN_IF_ERROR(SaveInput(
      source_, std::span(buffer_).subspan(next_, end_ - next_), state));
  for (uint64_t number : {bits_, bit_count_, missing_}) {
    AppendNumber(state, number);
  }
  return absl::OkStatus();
}

absl::Status RarInput::Restore(Decoder &state, Decoder &needed) {
  ASSIGN_OR_RETURN(std::string_view unread,
                   RestoreInput(source_, state, needed));
  bits_ = state.Number();
  bit_count_ = state.Number();
  missing_ = state.Number();
  // As many as Peek() ever has.
  constexpr uint64_t kMostBits = 24;
  if (!state.ok || unread.size() > buffer_.size() || bit_count_ > kMostBits ||
      8 * missing_ > bit_count_) {
    return NotPackedByRar();
  }
  std::ranges::copy(unread, buffer_.begin());
  end_ = unread.size();
  return absl::OkStatus();
}

absl::Status RarInput::End() const {
  if (!status_.ok()) return status_;
  return absl::DataLossError("A file that RAR packed ends too early");
}

void RarInput::Fill() {
  if (!status_.ok() || missing_ != 0) return;
  absl::StatusOr<size_t> count = source_.Read(buffer_);
  status_ = count.status();
  next_ = 0;
  // End() gives the error to whoever takes a bit that is not there.
  end_ = count.ok() ? *count : 0;
}

absl::Status RarPrefixCode::Init(std::span<const uint8_t> lengths) {
  entries_.assign(size_t{1} << kRarLongestCode, Entry());
  size_t begin = 0;
  for (size_t length = 1; length <= kRarLongestCode; ++length) {
    size_t count = size_t{1} << (kRarLongestCode - length);
    for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
      if (lengths[symbol] != length) continue;
      if (count > entries_.size() - begin) return NotPackedByRar();
      std::ranges::fill(std::span(entries_).subspan(begin, count),
                        Entry{.symbol = static_cast<uint16_t>(symbol),
                              .length = static_cast<uint16_t>(length)});
      begin += count;
    }
  }
  return absl::OkStatus();
}

}  // namespace refold
