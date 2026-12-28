// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/window_reads.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "refold/core/encoding.h"

namespace refold {
namespace {

constexpr uint64_t kWordBits = 64;

// The first position from `from` on whose bit is `set`, or the end.
uint64_t FindBit(std::span<const uint64_t> words, uint64_t from, bool set) {
  uint64_t flip = set ? 0 : ~uint64_t{0};
  uint64_t end = words.size() * kWordBits;
  if (from >= end) return end;
  size_t index = from / kWordBits;
  uint64_t word = (words[index] ^ flip) & (~uint64_t{0} << (from % kWordBits));
  while (word == 0) {
    ++index;
    if (index == words.size()) return end;
    word = words[index] ^ flip;
  }
  return index * kWordBits + static_cast<uint64_t>(std::countr_zero(word));
}

}  // namespace

absl::StatusOr<WindowReads> WindowReads::Create(uint64_t window) {
  size_t words = window / kWordBits + 1;
  std::unique_ptr<uint64_t[]> read(new (std::nothrow) uint64_t[words]());
  if (read == nullptr) {
    return absl::ResourceExhaustedError(absl::StrCat(
        "No memory to note the reads of a dictionary of ", window, " bytes"));
  }
  return WindowReads(window, std::move(read), words);
}

WindowReads::WindowReads(uint64_t window, std::unique_ptr<uint64_t[]> read,
                         size_t words)
    : window_(window), read_(std::move(read)), words_(words) {}

std::span<uint64_t> WindowReads::read() const {
  return bedrock::SpanOf(read_.get(), words_);
}

void WindowReads::Begin(uint64_t position) {
  std::ranges::fill(read(), 0);
  kept_.clear();
  pieces_.clear();
  checkpoint_ = position;
  begin_ = position - std::min(position, window_);
}

void WindowReads::OnRead(uint64_t position, uint64_t distance,
                         std::span<const uint8_t> bytes, bool keep) {
  uint64_t from = position - distance;
  // What was made since the checkpoint is there when it is decoded again.
  if (from >= checkpoint_) return;
  bytes = bytes.first(static_cast<size_t>(
      std::min<uint64_t>(bytes.size(), checkpoint_ - from)));
  uint64_t begin = from - begin_;
  uint64_t bit = begin;
  uint64_t end = begin + bytes.size();
  while (bit < end) {
    uint64_t shift = bit % kWordBits;
    uint64_t count = std::min(end - bit, kWordBits - shift);
    uint64_t mask = (~uint64_t{0} >> (kWordBits - count)) << shift;
    uint64_t &word = read()[bit / kWordBits];
    uint64_t fresh = mask & ~word;
    word |= mask;
    while (keep && fresh != 0) {
      uint64_t first = static_cast<uint64_t>(std::countr_zero(fresh));
      uint64_t length = static_cast<uint64_t>(std::countr_one(fresh >> first));
      uint64_t window = bit - shift + first;
      Keep(static_cast<uint32_t>(window),
           bytes.subspan(window - begin, length));
      fresh &= ~((~uint64_t{0} >> (kWordBits - length)) << first);
    }
    bit += count;
  }
}

void WindowReads::Keep(uint32_t window, std::span<const uint8_t> bytes) {
  if (pieces_.empty() ||
      pieces_.back().window + (kept_.size() - pieces_.back().kept) != window) {
    pieces_.push_back(
        {.window = window, .kept = static_cast<uint32_t>(kept_.size())});
  }
  kept_.insert(kept_.end(), bytes.begin(), bytes.end());
}

std::vector<ByteRange> WindowReads::Ranges() const {
  std::vector<ByteRange> ranges;
  uint64_t end = words_ * kWordBits;
  uint64_t begin = FindBit(read(), 0, true);
  while (begin < end) {
    uint64_t stop = FindBit(read(), begin, false);
    ranges.push_back({.begin = begin_ + begin, .end = begin_ + stop});
    begin = FindBit(read(), stop, true);
  }
  return ranges;
}

void WindowReads::ForEachKept(
    absl::FunctionRef<void(std::span<const uint8_t> bytes)> take) const {
  // With the length of each.
  std::vector<std::pair<Piece, uint32_t>> sorted;
  sorted.reserve(pieces_.size());
  for (size_t i = 0; i < pieces_.size(); ++i) {
    size_t end = i + 1 < pieces_.size() ? pieces_[i + 1].kept : kept_.size();
    sorted.emplace_back(pieces_[i],
                        static_cast<uint32_t>(end - pieces_[i].kept));
  }
  std::ranges::sort(sorted, {},
                    [](const auto &piece) { return piece.first.window; });
  for (const auto &[piece, length] : sorted) {
    take(std::span(kept_).subspan(piece.kept, length));
  }
}

uint64_t WindowReads::kept_memory() const {
  return kept_.capacity() + pieces_.capacity() * sizeof(Piece);
}

void WindowReads::ForgetKept() {
  // `= {}` would keep the memory.
  kept_ = std::vector<uint8_t>();
  pieces_ = std::vector<Piece>();
}

void WindowReads::Save(std::string &needed) const {
  std::vector<ByteRange> ranges = Ranges();
  AppendShortNumber(needed, ranges.size());
  uint64_t previous = begin_;
  for (const ByteRange &range : ranges) {
    AppendShortNumber(needed, range.begin - previous);
    AppendShortNumber(needed, range.end - range.begin);
    previous = range.end;
  }
  ForEachKept([&](std::span<const uint8_t> bytes) {
    needed.append(bytes.begin(), bytes.end());
  });
}

absl::Status RestoreWindow(Decoder &needed, uint64_t position,
                           std::span<uint8_t> window) {
  std::vector<ByteRange> ranges;
  uint64_t at = position - std::min<uint64_t>(position, window.size());
  for (uint64_t left = needed.ShortNumber(); needed.ok && left != 0; --left) {
    uint64_t gap = needed.ShortNumber();
    uint64_t length = needed.ShortNumber();
    if (!needed.ok || gap > position - at || length > position - at - gap) {
      return absl::DataLossError("A checkpoint needs what is behind it");
    }
    ranges.push_back({.begin = at + gap, .end = at + gap + length});
    at = ranges.back().end;
  }
  for (const ByteRange &range : ranges) {
    std::string_view bytes = needed.Bytes(range.end - range.begin);
    if (bytes.empty()) continue;
    size_t begin = static_cast<size_t>(range.begin % window.size());
    // It may go on at the front.
    size_t front = std::min(bytes.size(), window.size() - begin);
    std::ranges::copy(bytes.substr(0, front), window.subspan(begin).begin());
    std::ranges::copy(bytes.substr(front), window.begin());
  }
  if (!needed.ok) return absl::DataLossError("A checkpoint is cut");
  return absl::OkStatus();
}

}  // namespace refold
