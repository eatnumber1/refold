// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "zstd.h"

namespace refold {
namespace {

constexpr uint64_t kWordBits = 64;

constexpr size_t kStaged = size_t{128} * 1024;

// Appends `value` as a LEB128 number: seven bits a byte.
void AppendLeb128(uint64_t value, std::vector<uint8_t> &out) {
  while (value >= 0x80) {
    out.push_back(static_cast<uint8_t>(value) | 0x80);
    value >>= 7;
  }
  out.push_back(static_cast<uint8_t>(value));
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
  largest_bytes = std::max(largest_bytes, other.largest_bytes);
  compressed_checkpoints += other.compressed_checkpoints;
  compressed_from_bytes += other.compressed_from_bytes;
  compressed_bytes += other.compressed_bytes;
  movable_checkpoints += other.movable_checkpoints;
  moved_total_bytes += other.moved_total_bytes;
  return *this;
}

absl::StatusOr<std::unique_ptr<NeededByteStore>> NeededByteStore::Create(
    uint64_t limit) {
  std::unique_ptr<NeededByteStore> store(new NeededByteStore(limit));
  if (store->context_ == nullptr) {
    return absl::ResourceExhaustedError("No memory for a zstd compressor");
  }
  return store;
}

uint64_t NeededByteStore::FixedMemory() {
  // zstd's own figure for its default level, about 4 MiB, is not part of its
  // stable interface.
  return uint64_t{8} << 20;
}

NeededByteStore::NeededByteStore(uint64_t limit)
    : left_(limit), context_(ZSTD_createCCtx()), out_(ZSTD_CStreamOutSize()) {
  staged_.reserve(kStaged);
}

bool NeededByteStore::Take(uint64_t bytes) {
  if (bytes > left_) return false;
  left_ -= bytes;
  return true;
}

void NeededByteStore::Add(std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    size_t count = std::min(bytes.size(), kStaged - staged_.size());
    staged_.insert(staged_.end(), bytes.begin(),
                   bytes.begin() + static_cast<ptrdiff_t>(count));
    bytes = bytes.subspan(count);
    if (staged_.size() == kStaged) Compress(ZSTD_e_continue);
  }
}

uint64_t NeededByteStore::End() {
  Compress(ZSTD_e_end);
  return std::exchange(compressed_, 0);
}

void NeededByteStore::Compress(ZSTD_EndDirective directive) {
  ZSTD_inBuffer in = {.src = staged_.data(), .size = staged_.size(), .pos = 0};
  size_t left = 0;
  do {
    ZSTD_outBuffer out = {.dst = out_.data(), .size = out_.size(), .pos = 0};
    left = ZSTD_compressStream2(context_.get(), &out, &in, directive);
    // It fails only for wrong arguments, and for memory at the first call.
    CHECK(!ZSTD_isError(left)) << ZSTD_getErrorName(left);
    compressed_ += out.pos;
  } while (directive == ZSTD_e_end ? left != 0 : in.pos != in.size);
  staged_.clear();
}

absl::StatusOr<CheckpointMeter> CheckpointMeter::Create(
    uint64_t spacing, uint64_t window, uint64_t size,
    NeededByteStore *absl_nullable store, CheckpointCallback on_checkpoint) {
  window = std::min(window, size);
  size_t words = window / kWordBits + 1;
  std::unique_ptr<uint64_t[]> needed(new (std::nothrow) uint64_t[words]());
  if (needed == nullptr) {
    return absl::ResourceExhaustedError(absl::StrCat(
        "No memory to measure a dictionary of ", window, " bytes"));
  }
  return CheckpointMeter(spacing, window, size, std::move(needed), words, store,
                         std::move(on_checkpoint));
}

CheckpointMeter::CheckpointMeter(uint64_t spacing, uint64_t window,
                                 uint64_t size,
                                 std::unique_ptr<uint64_t[]> needed,
                                 size_t words,
                                 NeededByteStore *absl_nullable store,
                                 CheckpointCallback on_checkpoint)
    : spacing_(spacing),
      window_(window),
      size_(size),
      on_checkpoint_(std::move(on_checkpoint)),
      needed_storage_(std::move(needed)),
      needed_(bedrock::SpanOf(needed_storage_.get(), words)),
      store_(store),
      // A Piece holds 32 bits; no dictionary of LZMA is longer.
      keeping_(store != nullptr &&
               window <= std::numeric_limits<uint32_t>::max()) {}

void CheckpointMeter::Advance(uint64_t position) {
  while (position - segment_begin_ > spacing_) CompleteSegment();
}

void CheckpointMeter::OnState(uint64_t position, uint64_t bytes) {
  // The checkpoints before `position` have the state until now.
  Advance(position);
  if (position == segment_begin_) checkpoint_state_ = bytes;
  state_ = bytes;
}

void CheckpointMeter::OnDictionaryReset(uint64_t position, uint64_t bytes) {
  OnState(position, bytes);
  reset_ = position;
  reset_state_ = bytes;
  if (position == segment_begin_) {
    checkpoint_reset_ = reset_;
    checkpoint_reset_state_ = reset_state_;
  }
}

void CheckpointMeter::OnRead(uint64_t position, uint64_t distance,
                             std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    while (position - segment_begin_ >= spacing_) CompleteSegment();
    size_t count = static_cast<size_t>(
        std::min<uint64_t>(bytes.size(), segment_begin_ + spacing_ - position));
    uint64_t from = position - distance;
    // What the segment itself made is there when it is decoded again.
    if (from < segment_begin_) {
      Need(from, bytes.first(static_cast<size_t>(
                     std::min<uint64_t>(count, segment_begin_ - from))));
    }
    position += count;
    bytes = bytes.subspan(count);
  }
}

void CheckpointMeter::Finish() {
  Advance(size_);
  if (segment_begin_ > 0) CompleteSegment();
}

void CheckpointMeter::Need(uint64_t position, std::span<const uint8_t> bytes) {
  uint64_t begin = position - window_begin_;
  uint64_t bit = begin;
  uint64_t end = begin + bytes.size();
  while (bit < end) {
    uint64_t shift = bit % kWordBits;
    uint64_t count = std::min(end - bit, kWordBits - shift);
    uint64_t mask = (~uint64_t{0} >> (kWordBits - count)) << shift;
    uint64_t &word = needed_[bit / kWordBits];
    uint64_t fresh = mask & ~word;
    word |= mask;
    while (keeping_ && fresh != 0) {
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

void CheckpointMeter::Keep(uint32_t window, std::span<const uint8_t> bytes) {
  if (pieces_.empty() ||
      pieces_.back().window + (kept_.size() - pieces_.back().kept) != window) {
    pieces_.push_back(
        {.window = window, .kept = static_cast<uint32_t>(kept_.size())});
  }
  kept_.insert(kept_.end(), bytes.begin(), bytes.end());
  uint64_t takes = kept_.capacity() + pieces_.capacity() * sizeof(Piece);
  if (takes > taken_) {
    if (store_->Take(takes - taken_)) {
      taken_ = takes;
    } else {
      ForgetKept();
      keeping_ = false;
    }
  }
}

void CheckpointMeter::ForgetKept() {
  // `= {}` would keep the memory.
  kept_ = std::vector<uint8_t>();
  pieces_ = std::vector<Piece>();
  store_->Give(std::exchange(taken_, 0));
}

uint64_t CheckpointMeter::CompressKept(std::span<const uint8_t> table) {
  // The end of the last piece, for the subtraction below.
  std::vector<std::pair<Piece, uint32_t>> sorted;
  sorted.reserve(pieces_.size());
  for (size_t i = 0; i < pieces_.size(); ++i) {
    size_t end = i + 1 < pieces_.size() ? pieces_[i + 1].kept : kept_.size();
    sorted.emplace_back(pieces_[i],
                        static_cast<uint32_t>(end - pieces_[i].kept));
  }
  std::ranges::sort(sorted, {},
                    [](const auto &piece) { return piece.first.window; });
  store_->Add(table);
  for (const auto &[piece, length] : sorted) {
    store_->Add(std::span(kept_).subspan(piece.kept, length));
  }
  return store_->End();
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
    std::vector<uint8_t> table;
    uint64_t needed = 0;
    uint64_t previous = window_begin_;
    for (const ByteRange &range : ranges) {
      uint64_t length = range.end - range.begin;
      needed += length;
      AppendLeb128(range.begin - previous, table);
      AppendLeb128(length, table);
      previous = range.end;
    }
    IndexSize one = {.checkpoints = 1,
                     .full_window_bytes = segment_begin_ - window_begin_,
                     .needed_bytes = needed,
                     .ranges = ranges.size(),
                     .range_table_bytes = table.size(),
                     .state_bytes = checkpoint_state_};
    one.largest_bytes = one.TotalBytes();
    if (keeping_) {
      one.compressed_checkpoints = 1;
      one.compressed_from_bytes = needed + table.size();
      one.compressed_bytes = needed == 0 ? 0 : CompressKept(table);
    }
    // Nothing is lost by moving it: what lies between the reset and the
    // checkpoint reads nothing from before the reset either.
    bool movable = checkpoint_reset_ > 0 &&
                   segment_begin_ - checkpoint_reset_ < (spacing_ + 1) / 2;
    one.movable_checkpoints = movable ? 1 : 0;
    one.moved_total_bytes =
        movable ? checkpoint_reset_state_ : one.TotalBytes();
    index_size_ += one;
    on_checkpoint_(segment_begin_, ranges);
  }
  if (store_ != nullptr) {
    ForgetKept();
    keeping_ = window_ <= std::numeric_limits<uint32_t>::max();
  }
  segment_begin_ += spacing_;
  checkpoint_state_ = state_;
  checkpoint_reset_ = reset_;
  checkpoint_reset_state_ = reset_state_;
  window_begin_ = segment_begin_ - std::min(segment_begin_, window_);
}

}  // namespace refold
