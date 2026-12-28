// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with H.264 video, made again from the rest of the file and a record of
// its slices in less than they take (refold/h264_model.h). What the file is
// does not matter here: whoever reads its format says where the units are.
#ifndef REFOLD_H264_PACK_H_
#define REFOLD_H264_PACK_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/pieces.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"
#include "refold/slice_chunks.h"

namespace refold {

// How much work the slices are given. Each has a function of its own, below.
// What they save and take is in DESIGN.md, 6.5.
enum class H264Level {
  // Of H264FastModel. A film plays from it.
  kFast,
  // Of H264Model.
  kSmall,
  // Of H264DeepModel, for the deep archive only. It stores all that the model
  // knows, in less, and is some twenty times slower than kSmall both ways.
  kDeep,
};

struct H264PackOptions {
  // A chunk ends before the first picture that begins after so many bytes of
  // the file, or at the latest after four times as many. This is no part of how
  // chunks are stored. A read makes a whole chunk, and each chunk begins to
  // learn anew.
  size_t usual_chunk = 500'000;
  H264Level level = H264Level::kFast;
  // A chunk also ends once it has so many macroblocks, however few bytes they
  // are: a picture in which nothing moves may have 40, and a reader makes all
  // of them. These take some 1 s, of 1080p more than 300 pictures; of kSmall,
  // which counts a whole picture twice (H264Model::macroblocks()), some 90 and 3
  // s. Not for kDeep. The functions below refuse a chunk that goes on past it.
  static constexpr uint64_t MostMacroblocks(H264Level level) {
    switch (level) {
      case H264Level::kFast:
        return 5'000'000;
      case H264Level::kSmall:
        return 1'500'000;
      case H264Level::kDeep:
        break;
    }
    return std::numeric_limits<uint64_t>::max();
  }
  // Another limit than MostMacroblocks(level): fewer make a read shorter.
  std::optional<uint64_t> most_macroblocks = std::nullopt;
  // For kDeep, how many bytes of contexts each chunk's coder
  // remembers: 2^(4 + table_bits), of kFewestTableBits to kMostTableBits. Who
  // reads the chunk needs as many. A chunk says it itself.
  static constexpr uint32_t kFewestTableBits = 16;
  static constexpr uint32_t kMostTableBits = 26;
  uint32_t table_bits = 20;
};

// The parameter sets that a stream has shown, and where it is. A file may have
// several streams.
class H264Stream {
 public:
  // Takes a set to be in effect from here on, if `unit` is one. False if it is
  // none, or longer than any should be.
  bool Show(std::span<const uint8_t> unit);
  // Whether `unit` is a set that is in effect.
  bool Has(std::span<const uint8_t> unit) const;
  // Whether both have the same sets.
  bool IsLike(const H264Stream &other) const {
    return payloads_ == other.payloads_;
  }

 private:
  friend class H264PackWriter;

  // By the type of the unit and the id.
  absl::btree_map<std::pair<uint32_t, uint32_t>, std::vector<uint8_t>>
      payloads_;
  H264ParameterSets sets_;
  uint32_t last_frame_ = 0;
};

class H264ChunkCoder;

// Takes a file from the first byte to the last, and writes the rest and the
// record.
//
// To read a slice, to make sure that it comes back, and to store it are one
// walk. If that shows that it is none, the chunk's slices are written anew
// without it, and the rest of the chunk's are written with CABAC and compared
// before they are stored. For kDeep that is done from the start, as to write a
// chunk anew takes it long.
class H264PackWriter {
 public:
  using Written = WrittenSlices;

  // `rest` and `record` are empty files, and must outlive the writer.
  H264PackWriter(const H264PackOptions &options,
                 const bedrock::FileDescriptor &rest,
                 const bedrock::FileDescriptor &record);
  ~H264PackWriter();

  // What comes next in the file and is no slice.
  absl::Status Rest(std::span<const uint8_t> bytes);
  // Whether a longer unit that begins like this may be a slice for Slice.
  // `begin` are at least its first kMostHeader bytes. With `only_next`, no if
  // it is not of the same frame as the last slice of `stream` that was taken,
  // or the next one.
  static constexpr size_t kMostHeader = 512;
  static H264SliceBeginning Look(const H264Stream &stream,
                                 std::span<const uint8_t> begin,
                                 bool only_next);
  // Takes `unit` of `stream`, which comes next in the file behind
  // `length_bytes` bytes, 4 at most, that say how long it is, the highest
  // first. False if it is no slice that a record can have: then nothing was
  // taken.
  absl::StatusOr<bool> Slice(H264Stream &stream, std::span<const uint8_t> unit,
                             size_t length_bytes);
  absl::StatusOr<Written> Finish();

 private:
  struct Kept;

  // Begins anew what is said of the chunk's slices, if it is another chunk.
  void SeeChunk();
  // Writes one whose unit begins with `type`. False if it is no slice that
  // comes back: then `chunk` has some of it.
  static bool Write(const Kept &kept, uint8_t type,
                    std::span<const uint8_t> payload, H264ChunkCoder &chunk);
  // Drops what the chunk's coder has of a slice that was not taken.
  absl::Status Undo();

  const H264PackOptions options_;
  SliceChunks<H264ChunkCoder> chunks_;
  // Those of the chunk with this number, unless it has too many.
  std::vector<Kept> kept_;
  uint64_t kept_of_ = 0;
  // Whether the next slice is looked at before it is stored.
  bool looks_first_;
};

// "h264-fast-pack": the file, from the rest and the record that were written
// with kFast. It has no parameters.
std::unique_ptr<const Function> H264FastPackFunction();
// "h264-pack": the same of kSmall.
std::unique_ptr<const Function> H264PackFunction();
// "h264-deep-pack": the same of kDeep.
std::unique_ptr<const Function> H264DeepPackFunction();
// The one of `level` that refuses a chunk with another limit than
// MostMacroblocks(level), as H264PackOptions::most_macroblocks makes them.
std::unique_ptr<const Function> H264PackWithLimit(
    H264Level level, uint64_t most_macroblocks);

}  // namespace refold

#endif  // REFOLD_H264_PACK_H_
