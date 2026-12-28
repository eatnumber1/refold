// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoint_meter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/window_reads.h"
#include "zstd.h"

namespace refold {
namespace {

constexpr size_t kStaged = size_t{128} * 1024;

// Appends `value` as a LEB128 number: seven bits a byte.
void AppendLeb128(uint64_t value, std::vector<uint8_t> &out) {
  while (value >= 0x80) {
    out.push_back(static_cast<uint8_t>(value) | 0x80);
    value >>= 7;
  }
  out.push_back(static_cast<uint8_t>(value));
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
  ASSIGN_OR_RETURN(WindowReads reads, WindowReads::Create(window));
  return CheckpointMeter(spacing, window, size, std::move(reads), store,
                         std::move(on_checkpoint));
}

CheckpointMeter::CheckpointMeter(uint64_t spacing, uint64_t window,
                                 uint64_t size, WindowReads reads,
                                 NeededByteStore *absl_nullable store,
                                 CheckpointCallback on_checkpoint)
    : spacing_(spacing),
      window_(window),
      size_(size),
      on_checkpoint_(std::move(on_checkpoint)),
      reads_(std::move(reads)),
      store_(store),
      // WindowReads keeps no more; no dictionary of LZMA is longer.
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
    reads_.OnRead(position, distance, bytes.first(count), keeping_);
    if (keeping_) TakeRoom();
    position += count;
    bytes = bytes.subspan(count);
  }
}

void CheckpointMeter::Finish() {
  Advance(size_);
  if (segment_begin_ > 0) CompleteSegment();
}

void CheckpointMeter::TakeRoom() {
  uint64_t takes = reads_.kept_memory();
  if (takes <= taken_) return;
  if (store_->Take(takes - taken_)) {
    taken_ = takes;
  } else {
    ForgetKept();
    keeping_ = false;
  }
}

void CheckpointMeter::ForgetKept() {
  reads_.ForgetKept();
  store_->Give(std::exchange(taken_, 0));
}

uint64_t CheckpointMeter::CompressKept(std::span<const uint8_t> table) {
  store_->Add(table);
  reads_.ForEachKept(
      [&](std::span<const uint8_t> bytes) { store_->Add(bytes); });
  return store_->End();
}

void CheckpointMeter::CompleteSegment() {
  // The start of the stream needs no checkpoint.
  if (segment_begin_ > 0) {
    std::vector<ByteRange> ranges = reads_.Ranges();
    std::vector<uint8_t> table;
    uint64_t needed = 0;
    uint64_t previous = reads_.begin();
    for (const ByteRange &range : ranges) {
      uint64_t length = range.end - range.begin;
      needed += length;
      AppendLeb128(range.begin - previous, table);
      AppendLeb128(length, table);
      previous = range.end;
    }
    IndexSize one = {.checkpoints = 1,
                     .full_window_bytes = segment_begin_ - reads_.begin(),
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
  reads_.Begin(segment_begin_);
}

}  // namespace refold
