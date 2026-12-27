// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Decodes an LZMA or LZMA2 stream with the LZMA SDK's decoder, and reports
// each read of the dictionary to checkpoint meters.
#ifndef REFOLD_LZMA_SOURCE_H_
#define REFOLD_LZMA_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/Lzma2Dec.h"
#include "lzma_sdk/LzmaDec.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"

namespace refold {

enum class LzmaFormat { kLzma, kLzma2 };

// The dictionary that a coder's properties ask for.
absl::StatusOr<uint64_t> LzmaDictionarySize(LzmaFormat format,
                                            std::span<const uint8_t> props);

// Where an LZMA2 stream starts afresh. All 0 for LZMA, which never does.
struct Lzma2Resets {
  // Chunks that need nothing from before them: a checkpoint there is free.
  uint64_t dictionary = 0;
  // Chunks that reset the probabilities but still read the dictionary.
  uint64_t state = 0;
  // The most output between two dictionary resets, or a reset and an end.
  uint64_t longest_run = 0;
};

class LzmaSource : public ByteSource {
 public:
  // Decodes `size` bytes from `packed`. With `meters`, which must outlive the
  // source, it goes symbol by symbol and is several times slower.
  static absl::StatusOr<std::unique_ptr<LzmaSource>> Create(
      LzmaFormat format, std::span<const uint8_t> props, uint64_t size,
      std::unique_ptr<ByteSource> packed,
      std::span<CheckpointMeter> meters = {});
  ~LzmaSource() override;

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;

  // What has been seen so far; complete at the end of the stream.
  Lzma2Resets resets() const;

 private:
  LzmaSource(LzmaFormat format, uint64_t size, size_t window,
             std::unique_ptr<ByteSource> packed,
             std::span<CheckpointMeter> meters);

  absl::Status DecodeUpTo(size_t limit);
  // One call of the SDK's decoder; returns whether it used or made any bytes.
  absl::StatusOr<bool> Step(size_t limit);
  // The most bytes the next step may make, so that they are all of one kind.
  size_t StepLimit() const;
  // The size of a decoder state saved from here on: the registers and, if what
  // follows may go on from them, the probabilities that the literal settings
  // use.
  uint64_t StateBytes(bool probabilities) const;
  // The byte that a literal just after a match is decoded with.
  uint8_t MatchedByte() const;
  void ReportReads(uint32_t old_state, uint32_t old_rep0, uint8_t matched,
                   uint64_t made);
  // Reads the header of the next LZMA2 chunk.
  absl::Status NextChunk();
  absl::Status Refill();
  std::span<const uint8_t> input() const {
    return std::span(input_).subspan(input_begin_, input_end_ - input_begin_);
  }

  LzmaFormat format_;
  uint64_t size_;
  uint64_t position_ = 0;
  std::unique_ptr<ByteSource> packed_;
  std::span<CheckpointMeter> meters_;
  // The LZMA decoder is the one inside the LZMA2 decoder, for both formats.
  CLzma2Dec decoder_{};
  // Not zeroed: the pages of a dictionary that a stream never fills stay
  // untouched. Read before written only by a stream that the SDK refuses.
  size_t window_size_;
  std::unique_ptr<uint8_t[]> window_;
  std::vector<uint8_t> input_;
  size_t input_begin_ = 0;
  size_t input_end_ = 0;
  // What is left to make of the LZMA2 chunk, or of the whole LZMA stream.
  uint64_t chunk_left_ = 0;
  // Whether the chunk is stored bytes, which read no dictionary.
  bool chunk_stored_ = false;
  // Whether the decoder will reset its state before the next symbol.
  bool state_resets_ = true;
  Lzma2Resets resets_;
  uint64_t run_begin_ = 0;
};

}  // namespace refold

#endif  // REFOLD_LZMA_SOURCE_H_
