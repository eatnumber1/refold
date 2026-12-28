// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Decodes Deflate and Deflate64 streams.
#ifndef REFOLD_DEFLATE_SOURCE_H_
#define REFOLD_DEFLATE_SOURCE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/core/encoding.h"
#include "refold/window_reads.h"

namespace refold {

enum class DeflateFormat : uint8_t { kDeflate, kDeflate64 };

// The farthest that a match reaches back.
uint64_t DeflateWindow(DeflateFormat format);

// What a checkpoint stores beside the needed bytes: the positions in the packed
// stream of the next bit and of the header of its block, whose tables are made
// again from there, and what is left of the match that the checkpoint cuts.
inline constexpr uint64_t kDeflateStateBytes = 8 + 8 + 4 + 4;

// Decodes a Deflate stream with zlib, the usual decoder.
absl::StatusOr<std::unique_ptr<ByteSource>> OpenWithZlib(
    std::unique_ptr<ByteSource> packed);

// Decodes either format, has checkpoints, and tells the meters of the reads of
// the window, which zlib does not.
class DeflateSource : public ByteSource {
 public:
  // Of `size` bytes. `meters` must outlive the source.
  DeflateSource(DeflateFormat format, uint64_t size,
                std::unique_ptr<ByteSource> packed,
                std::span<CheckpointMeter> meters = {});

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override;
  absl::Status Save(std::string &state, size_t &unread) override;
  absl::Status SaveNeeded(std::string &needed) override;
  absl::Status Restore(Decoder &state, Decoder &needed) override;

 private:
  // A canonical Huffman code.
  class Code {
   public:
    // From the length of each symbol's code, 0 for one that has none.
    absl::Status Build(std::span<const uint8_t> lengths);
    // Such lengths, and the code from them.
    void Save(std::string &state) const;
    absl::Status Restore(Decoder &state);

    static constexpr unsigned kMostBits = 15;
    static constexpr unsigned kFastBits = 10;
    // Of the codes no longer than kFastBits, by the next bits of the stream:
    // the symbol and the length. The length is 0 for a longer code.
    struct Entry {
      uint16_t symbol = 0;
      uint8_t length = 0;
    };
    std::array<Entry, size_t{1} << kFastBits> fast{};
    // How many codes have each length, and the symbols in the order of their
    // codes.
    std::array<uint16_t, kMostBits + 1> counts{};
    std::array<uint16_t, 288> symbols{};
  };
  enum class Part : uint8_t { kHeader, kStored, kCoded, kEnd };

  // Makes up to `out` bytes; 0 if a block has just begun or ended.
  absl::StatusOr<size_t> Step(std::span<uint8_t> out);
  absl::Status ReadHeader();
  absl::Status ReadCodes();
  absl::StatusOr<size_t> CopyStored(std::span<uint8_t> out);
  absl::StatusOr<size_t> DecodeSymbols(std::span<uint8_t> out);
  absl::Status BeginMatch(unsigned symbol);
  size_t CopyMatch(std::span<uint8_t> out);

  // At least `count` bits, up to 32, if the stream has that many.
  absl::Status Fill(unsigned count);
  absl::StatusOr<uint32_t> Bits(unsigned count);
  absl::StatusOr<unsigned> Symbol(const Code &code);

  DeflateFormat format_;
  uint64_t size_;
  std::unique_ptr<ByteSource> packed_;
  std::span<CheckpointMeter> meters_;
  uint64_t position_ = 0;
  // The last bytes made, at their position modulo the size.
  std::vector<uint8_t> window_;

  uint64_t read_ = 0;
  std::vector<uint8_t> input_;
  size_t input_begin_ = 0;
  size_t input_end_ = 0;
  uint64_t bits_ = 0;
  unsigned bit_count_ = 0;

  Part part_ = Part::kHeader;
  bool last_block_ = false;
  uint32_t stored_left_ = 0;
  uint32_t match_left_ = 0;
  uint32_t match_distance_ = 0;
  Code literals_;
  Code distances_;
  // From the first Save on.
  std::optional<WindowReads> reads_;
};

}  // namespace refold

#endif  // REFOLD_DEFLATE_SOURCE_H_
