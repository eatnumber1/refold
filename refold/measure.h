// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Measures the blocks of 7z archives: what decoding one whole costs, and what
// an index of checkpoints into it would take (DESIGN.md, "Sparse checkpoints
// for long streams").
#ifndef REFOLD_MEASURE_H_
#define REFOLD_MEASURE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/checkpoint_meter.h"
#include "refold/lzma_source.h"

namespace refold {

struct SpacingReport {
  uint64_t spacing = 0;
  // Of the block's LZMA and LZMA2 streams together: BCJ2 has several.
  IndexSize index;
};

struct BlockReport {
  // The coders, as MethodNames has them.
  std::string method;
  uint64_t packed_size = 0;
  uint64_t unpacked_size = 0;
  // What decoding the block whole costs: the baseline.
  uint64_t decoder_memory = 0;
  absl::Duration decode_cpu = absl::ZeroDuration();
  // The block's bytes that the archive has a CRC-32 for; all of them matched.
  uint64_t checked_bytes = 0;
  // Of its LZMA2 streams together; the longest run is the longest of any.
  Lzma2Resets resets;
  // One for each spacing that the block is longer than, if it has an LZMA or
  // LZMA2 stream; the others need no checkpoint or cannot have a small one.
  std::vector<SpacingReport> spacings;
};

// Decodes `block` whole, checks it against the archive's CRC-32s, then
// decodes its LZMA streams again to measure checkpoints at each of
// `spacings`. kCancelled soon after `stop` is set.
absl::StatusOr<BlockReport> MeasureBlock(const bedrock::FileDescriptor &file,
                                         const Block &block,
                                         std::span<const uint64_t> spacings,
                                         const bedrock::TerminationFlag &stop);

// The two parts of MeasureBlock. The first makes the report without its
// checkpoints and resets, and the second adds those to it.
absl::StatusOr<BlockReport> DecodeWhole(const bedrock::FileDescriptor &file,
                                        const Block &block,
                                        const bedrock::TerminationFlag &stop);
absl::Status MeasureCheckpoints(const bedrock::FileDescriptor &file,
                                const Block &block,
                                std::span<const uint64_t> spacings,
                                const bedrock::TerminationFlag &stop,
                                BlockReport &report);

// The report as one line of JSON, without the newline. `path` is bytes, which
// it escapes.
std::string BlockJson(std::string_view path, size_t block,
                      const BlockReport &report);
// The line of a block that could not be measured.
std::string FailureJson(std::string_view path, size_t block,
                        const absl::Status &status);
// The line of an archive whose blocks could not be read.
std::string FailureJson(std::string_view path, const absl::Status &status);

// The figures of many blocks, by method. It names no file.
class Summary {
 public:
  explicit Summary(std::vector<uint64_t> spacings);

  void AddArchive() { ++archives_; }
  // An archive, or a directory, that could not be read.
  void AddFailure(const absl::Status &status);
  // A block that could not be measured.
  void AddFailure(const Block &block, const absl::Status &status);
  void AddBlock(const BlockReport &report);

  // The tables of milestone 1, in Markdown.
  std::string Markdown() const;

 private:
  struct MethodTotals {
    uint64_t blocks = 0;
    uint64_t packed_size = 0;
    uint64_t unpacked_size = 0;
    uint64_t largest_block = 0;
    uint64_t largest_memory = 0;
    absl::Duration decode_cpu = absl::ZeroDuration();
    Lzma2Resets resets;
  };
  struct SpacingTotals {
    // Every block no longer than the spacing, whatever its method.
    uint64_t short_blocks = 0;
    uint64_t short_bytes = 0;
    struct Measured {
      uint64_t blocks = 0;
      uint64_t unpacked_size = 0;
      IndexSize index;
    };
    absl::btree_map<std::string, Measured> by_method;
  };

  uint64_t archives_ = 0;
  uint64_t blocks_ = 0;
  uint64_t unpacked_size_ = 0;
  uint64_t checked_bytes_ = 0;
  absl::btree_map<std::string, MethodTotals> methods_;
  absl::btree_map<uint64_t, SpacingTotals> spacings_;
  absl::btree_map<std::string, uint64_t> failures_;
};

// A size such as "64MiB", "512KiB", "1GiB" or "4096"; an error for 0.
absl::StatusOr<uint64_t> ParseSize(std::string_view text);

}  // namespace refold

#endif  // REFOLD_MEASURE_H_
