// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measures what checkpoints into a long LZMA stream would have to store
// (DESIGN.md, "Sparse checkpoints for long streams"): the bytes before each
// checkpoint that decoding from it to the next one reads.
#ifndef REFOLD_CHECKPOINT_METER_H_
#define REFOLD_CHECKPOINT_METER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/statusor.h"

namespace refold {

// The bytes [begin, end) of a stream's output.
struct ByteRange {
  uint64_t begin = 0;
  uint64_t end = 0;

  friend bool operator==(const ByteRange &, const ByteRange &) = default;
};

// What the checkpoints of a stream, or of many, take together.
struct IndexSize {
  uint64_t checkpoints = 0;
  // The whole dictionary at each checkpoint: what the sparse form saves.
  uint64_t full_window_bytes = 0;
  // The bytes the decoder reads from before its checkpoint.
  uint64_t needed_bytes = 0;
  // The separate stretches those bytes lie in.
  uint64_t ranges = 0;
  // The positions of the stretches: for each its distance from the one before
  // and its length, as LEB128 numbers.
  uint64_t range_table_bytes = 0;
  // The decoder's own state: probabilities, range coder and distances.
  uint64_t state_bytes = 0;

  uint64_t TotalBytes() const {
    return needed_bytes + range_table_bytes + state_bytes;
  }
  IndexSize &operator+=(const IndexSize &other);
  friend bool operator==(const IndexSize &, const IndexSize &) = default;
};

// Told of every read of the dictionary, in the order of the output, it finds
// the needed bytes of a checkpoint at each multiple of the spacing inside the
// stream.
class CheckpointMeter {
 public:
  // Gets each checkpoint's position and its needed bytes, sorted, when the
  // stretch of output that it serves is complete.
  using CheckpointCallback =
      absl::AnyInvocable<void(uint64_t, std::span<const ByteRange>)>;

  // `window` is the farthest that a read goes back, and `size` the length of
  // the stream. `spacing` is not 0. kResourceExhausted if there is no memory
  // for a bit for each byte of the window.
  static absl::StatusOr<CheckpointMeter> Create(
      uint64_t spacing, uint64_t window, uint64_t size,
      CheckpointCallback on_checkpoint = [](uint64_t,
                                            std::span<const ByteRange>) {});

  // From `position` on, the decoder's state takes `bytes`. `position` never
  // goes down from one call of this or OnRead to the next.
  void OnState(uint64_t position, uint64_t bytes);

  // The output bytes [position, position + length) were each made from the
  // byte `distance` before them. `position` never goes down from one call to
  // the next, and `distance` is at most the window and `position`.
  void OnRead(uint64_t position, uint64_t distance, uint64_t length);

  // The stream has ended: completes the checkpoints that are left.
  void Finish();

  uint64_t spacing() const { return spacing_; }
  // Complete after Finish.
  const IndexSize &index_size() const { return index_size_; }

 private:
  CheckpointMeter(uint64_t spacing, uint64_t window, uint64_t size,
                  std::unique_ptr<uint64_t[]> needed, size_t words,
                  CheckpointCallback on_checkpoint);

  void Need(ByteRange range);
  void CompleteSegment();
  std::vector<ByteRange> TakeNeeded();

  uint64_t spacing_;
  uint64_t window_;
  uint64_t size_;
  CheckpointCallback on_checkpoint_;
  // The output [segment_begin_, segment_begin_ + spacing_) is being decoded,
  // from a checkpoint at its start.
  uint64_t segment_begin_ = 0;
  // Position of the bitmap's first bit: the start of the window at the
  // checkpoint.
  uint64_t window_begin_ = 0;
  // A bit for each byte of the window: whether the segment has read it.
  std::unique_ptr<uint64_t[]> needed_storage_;
  std::span<uint64_t> needed_;
  // The size of the decoder's state at the checkpoint, and now.
  uint64_t checkpoint_state_ = 0;
  uint64_t state_ = 0;
  IndexSize index_size_;
};

}  // namespace refold

#endif  // REFOLD_CHECKPOINT_METER_H_
