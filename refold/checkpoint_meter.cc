// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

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

CheckpointMeter::CheckpointMeter(uint64_t spacing, uint64_t window,
                                 uint64_t size,
                                 CheckpointCallback on_checkpoint)
    : spacing_(spacing),
      window_(std::min(window, size)),
      size_(size),
      on_checkpoint_(std::move(on_checkpoint)),
      needed_(window_ / kWordBits + 1) {}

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

void CheckpointMeter::Finish(uint64_t state) {
  while (size_ - segment_begin_ > spacing_) CompleteSegment();
  if (segment_begin_ > 0) CompleteSegment();
  index_size_.state_bytes = index_size_.checkpoints * state;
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
  window_begin_ = segment_begin_ - std::min(segment_begin_, window_);
}

}  // namespace refold
