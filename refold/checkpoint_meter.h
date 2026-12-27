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

#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/statusor.h"
#include "zstd.h"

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
  // The most that one of the checkpoints takes.
  uint64_t largest_bytes = 0;
  // Checkpoints whose needed bytes and range table were compressed with zstd,
  // each by itself, what those took before, and what they take after.
  uint64_t compressed_checkpoints = 0;
  uint64_t compressed_from_bytes = 0;
  uint64_t compressed_bytes = 0;
  // Checkpoints with a dictionary reset at them, or less than half a spacing
  // before, and what all the checkpoints take if those stand at the resets.
  uint64_t movable_checkpoints = 0;
  uint64_t moved_total_bytes = 0;

  uint64_t TotalBytes() const {
    return needed_bytes + range_table_bytes + state_bytes;
  }
  IndexSize &operator+=(const IndexSize &other);
  friend bool operator==(const IndexSize &, const IndexSize &) = default;
};

// Keeps the needed bytes of checkpoints until they are compressed, for all the
// meters of one stream. Not thread-safe.
class NeededByteStore {
 public:
  // The meters together keep about `limit` bytes; a checkpoint that needs more
  // is not compressed.
  static absl::StatusOr<std::unique_ptr<NeededByteStore>> Create(
      uint64_t limit);
  // The memory beyond `limit` that a store takes.
  static uint64_t FixedMemory();

 private:
  friend class CheckpointMeter;
  struct FreeContext {
    void operator()(ZSTD_CCtx *absl_nonnull context) const {
      ZSTD_freeCCtx(context);
    }
  };

  explicit NeededByteStore(uint64_t limit);

  bool Take(uint64_t bytes);
  void Give(uint64_t bytes) { left_ += bytes; }
  // Between Begin and End, Add gets the bytes in order; End returns the
  // compressed size.
  void Add(std::span<const uint8_t> bytes);
  uint64_t End();
  void Compress(ZSTD_EndDirective directive);

  uint64_t left_;
  std::unique_ptr<ZSTD_CCtx, FreeContext> context_;
  std::vector<uint8_t> staged_;
  std::vector<uint8_t> out_;
  uint64_t compressed_ = 0;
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
  // for a bit for each byte of the window. With a `store`, which must outlive
  // the meter, it also compresses the checkpoints.
  static absl::StatusOr<CheckpointMeter> Create(
      uint64_t spacing, uint64_t window, uint64_t size,
      NeededByteStore *absl_nullable store = nullptr,
      CheckpointCallback on_checkpoint = [](uint64_t,
                                            std::span<const ByteRange>) {});

  // From `position` on, the decoder's state takes `bytes`. `position` never
  // goes down from one call of these three to the next.
  void OnState(uint64_t position, uint64_t bytes);

  // Nothing from `position` on reads the dictionary before it, and a state
  // saved there takes `bytes`.
  void OnDictionaryReset(uint64_t position, uint64_t bytes);

  // The output from `position` was made from `bytes`, which lie `distance`
  // before it. `distance` is at most the window and `position`.
  void OnRead(uint64_t position, uint64_t distance,
              std::span<const uint8_t> bytes);

  // The stream has ended: completes the checkpoints that are left.
  void Finish();

  uint64_t spacing() const { return spacing_; }
  // Complete after Finish.
  const IndexSize &index_size() const { return index_size_; }

 private:
  CheckpointMeter(uint64_t spacing, uint64_t window, uint64_t size,
                  std::unique_ptr<uint64_t[]> needed, size_t words,
                  NeededByteStore *absl_nullable store,
                  CheckpointCallback on_checkpoint);

  // A stretch of kept bytes: where it begins in the window, and in `kept_`.
  // It ends where the next one begins there.
  struct Piece {
    uint32_t window;
    uint32_t kept;
  };

  // Completes the checkpoints whose stretch of output ends before `position`.
  void Advance(uint64_t position);
  // `bytes` lie from `position` on.
  void Need(uint64_t position, std::span<const uint8_t> bytes);
  void Keep(uint32_t window, std::span<const uint8_t> bytes);
  void ForgetKept();
  // The compressed size of the range table and the kept bytes.
  uint64_t CompressKept(std::span<const uint8_t> table);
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
  // The last dictionary reset up to the checkpoint, and up to now. The start of
  // the stream is none. Each with the size of the state there.
  uint64_t checkpoint_reset_ = 0;
  uint64_t checkpoint_reset_state_ = 0;
  uint64_t reset_ = 0;
  uint64_t reset_state_ = 0;
  NeededByteStore *absl_nullable store_;
  // The needed bytes in the order that they were first read in, until they are
  // too many for the store.
  bool keeping_;
  std::vector<uint8_t> kept_;
  std::vector<Piece> pieces_;
  uint64_t taken_ = 0;
  IndexSize index_size_;
};

}  // namespace refold

#endif  // REFOLD_CHECKPOINT_METER_H_
