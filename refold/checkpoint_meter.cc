// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"

namespace refold {
namespace {

constexpr uint64_t kWordBits = 64;

// The length of `value` as a LEB128 number: seven bits a byte.
uint64_t Leb128Size(uint64_t value) {
  return std::max<uint64_t>(
      1, (static_cast<uint64_t>(std::bit_width(value)) + 6) / 7);
}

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

IndexSize &IndexSize::operator+=(const IndexSize &other) {
  checkpoints += other.checkpoints;
  full_window_bytes += other.full_window_bytes;
  needed_bytes += other.needed_bytes;
  ranges += other.ranges;
  range_table_bytes += other.range_table_bytes;
  state_bytes += other.state_bytes;
  return *this;
}

absl::StatusOr<CheckpointMeter> CheckpointMeter::Create(
    uint64_t spacing, uint64_t window, uint64_t size,
    CheckpointCallback on_checkpoint) {
  window = std::min(window, size);
  size_t words = window / kWordBits + 1;
  std::unique_ptr<uint64_t[]> needed(new (std::nothrow) uint64_t[words]());
  if (needed == nullptr) {
    return absl::ResourceExhaustedError(absl::StrCat(
        "No memory to measure a dictionary of ", window, " bytes"));
  }
  return CheckpointMeter(spacing, window, size, std::move(needed), words,
                         std::move(on_checkpoint));
}

CheckpointMeter::CheckpointMeter(uint64_t spacing, uint64_t window,
                                 uint64_t size,
                                 std::unique_ptr<uint64_t[]> needed,
                                 size_t words, CheckpointCallback on_checkpoint)
    : spacing_(spacing),
      window_(window),
      size_(size),
      on_checkpoint_(std::move(on_checkpoint)),
      needed_storage_(std::move(needed)),
      needed_(bedrock::SpanOf(needed_storage_.get(), words)) {}

void CheckpointMeter::OnState(uint64_t position, uint64_t bytes) {
  // The checkpoints before `position` have the state until now.
  while (position - segment_begin_ > spacing_) CompleteSegment();
  if (position == segment_begin_) checkpoint_state_ = bytes;
  state_ = bytes;
}

void CheckpointMeter::OnRead(uint64_t position, uint64_t distance,
                             uint64_t length) {
  while (length > 0) {
    while (position - segment_begin_ >= spacing_) CompleteSegment();
    uint64_t count = std::min(length, segment_begin_ + spacing_ - position);
    uint64_t from = position - distance;
    // What the segment itself made is there when it is decoded again.
    uint64_t to = std::min(from + count, segment_begin_);
    if (from < to) Need({.begin = from, .end = to});
    position += count;
    length -= count;
  }
}

void CheckpointMeter::Finish() {
  while (size_ - segment_begin_ > spacing_) CompleteSegment();
  if (segment_begin_ > 0) CompleteSegment();
}

void CheckpointMeter::Need(ByteRange range) {
  uint64_t bit = range.begin - window_begin_;
  uint64_t end = range.end - window_begin_;
  while (bit < end) {
    uint64_t shift = bit % kWordBits;
    uint64_t count = std::min(end - bit, kWordBits - shift);
    needed_[bit / kWordBits] |= (~uint64_t{0} >> (kWordBits - count)) << shift;
    bit += count;
  }
}

std::vector<ByteRange> CheckpointMeter::TakeNeeded() {
  std::vector<ByteRange> ranges;
  uint64_t end = needed_.size() * kWordBits;
  uint64_t begin = FindBit(needed_, 0, true);
  while (begin < end) {
    uint64_t stop = FindBit(needed_, begin, false);
    ranges.push_back(
        {.begin = window_begin_ + begin, .end = window_begin_ + stop});
    begin = FindBit(needed_, stop, true);
  }
  std::ranges::fill(needed_, 0);
  return ranges;
}

void CheckpointMeter::CompleteSegment() {
  // The start of the stream needs no checkpoint.
  if (segment_begin_ > 0) {
    std::vector<ByteRange> ranges = TakeNeeded();
    ++index_size_.checkpoints;
    index_size_.state_bytes += checkpoint_state_;
    index_size_.full_window_bytes += segment_begin_ - window_begin_;
    index_size_.ranges += ranges.size();
    uint64_t previous = window_begin_;
    for (const ByteRange &range : ranges) {
      uint64_t length = range.end - range.begin;
      index_size_.needed_bytes += length;
      index_size_.range_table_bytes +=
          Leb128Size(range.begin - previous) + Leb128Size(length);
      previous = range.end;
    }
    on_checkpoint_(segment_begin_, ranges);
  }
  segment_begin_ += spacing_;
  checkpoint_state_ = state_;
  window_begin_ = segment_begin_ - std::min(segment_begin_, window_);
}

}  // namespace refold
