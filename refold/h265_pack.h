// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with H.265 video, made again from the rest of the file and a record of
// its slices in less than they take. What the file is does not matter here:
// whoever reads its format says where the units are.
#ifndef REFOLD_H265_PACK_H_
#define REFOLD_H265_PACK_H_

#include <cstddef>
#include <cstdint>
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
#include "refold/h265_headers.h"
#include "refold/h265_picture.h"
#include "refold/h265_slice.h"
#include "refold/slice_chunks.h"

namespace refold {

// How the slices are stored, by functions of their own. What both have in
// common is all but the slices' elements.
enum class H265Level : uint8_t {
  // By H265Model: "h265-pack".
  kSmall,
  // By H265FastModel, which takes a tenth of the time and saves about two
  // thirds as much: "h265-fast-pack".
  kFast,
};

// A read makes a whole chunk, and each chunk begins to learn anew. So a chunk
// ends before the first picture that begins after so much. These are no part of
// how chunks are stored.
struct H265PackOptions {
  // With the other one, a film of more than a few Mbit/s can't be read as fast
  // as it plays, and takes longer to store than docs/performance.md allows.
  H265Level level = H265Level::kFast;
  // In bytes of the file. After four times as many it ends before any slice
  // that does not depend on the one before it.
  size_t usual_chunk = 500'000;
  // In cells (refold/h265_picture.h) of its slices: one that says nothing new
  // takes a few bytes, and time. After twice as many it ends before any slice
  // that does not depend on the one before it.
  uint64_t usual_cells = 40'000'000;
};

// The parameter sets that a stream has shown, and where it is. A file may have
// several streams.
class H265Stream {
 public:
  // Takes a set to be in effect from here on, if `unit` is one. False if it is
  // none, or longer than any should be.
  bool Show(std::span<const uint8_t> unit);
  // Whether `unit` is a set that is in effect.
  bool Has(std::span<const uint8_t> unit) const;
  // Whether both have the same sets.
  bool IsLike(const H265Stream &other) const {
    return payloads_ == other.payloads_;
  }

 private:
  friend class H265PackWriter;

  // By the type of the unit and the id.
  absl::btree_map<std::pair<uint32_t, uint32_t>, std::vector<uint8_t>>
      payloads_;
  H265ParameterSets sets_;
  // The last slice that was taken.
  H265ParameterSets::Before before_;
  std::optional<int32_t> last_order_;
};

class H265ChunkCoder;

// Takes a file from the first byte to the last, and writes the rest and the
// record.
//
// To read a slice, to make sure that it comes back, and to store it are one
// walk. If that shows that it is none, or should not be in this chunk, the
// chunk's slices are written anew without it. Then it, and the rest of the
// chunk's, are looked at before they are stored, so that takes no more than
// twice as long.
class H265PackWriter {
 public:
  using Written = WrittenSlices;

  // The most that a chunk has, of the file and also of the rest. What reads a
  // chunk refuses a larger one, so that no read takes long.
  static constexpr size_t kMostChunk = size_t{4} << 20;
  // The same in cells. It may only grow: a store may have chunks of so many.
  static constexpr uint64_t kMostCells = 80'000'000;
  static_assert(2 * H265PackOptions().usual_cells <= kMostCells);

  // `rest` and `record` are empty files, and must outlive the writer.
  H265PackWriter(const H265PackOptions &options,
                 const bedrock::FileDescriptor &rest,
                 const bedrock::FileDescriptor &record);
  ~H265PackWriter();

  // What comes next in the file and is no slice.
  absl::Status Rest(std::span<const uint8_t> bytes);
  // Whether a longer unit that begins like this may be a slice for Slice.
  // `begin` are at least its first kMostHeader bytes. With `only_next`, no if
  // it is not of a picture near the last one of `stream` that was taken.
  static constexpr size_t kMostHeader = 1024;
  H265SliceBeginning Look(const H265Stream &stream,
                          std::span<const uint8_t> begin, bool only_next);
  // Takes `unit` of `stream`, which comes next in the file behind
  // `length_bytes` bytes, 4 at most, that say how long it is, the highest
  // first. False if it is no slice that a record can have: then nothing was
  // taken.
  absl::StatusOr<bool> Slice(H265Stream &stream, std::span<const uint8_t> unit,
                             size_t length_bytes);
  absl::StatusOr<Written> Finish();

 private:
  // A slice of the chunk, to write it again.
  struct Kept;
  // A slice that may come next.
  struct Next {
    const H265UnitHeader &header;
    const H265ParameterSets::Slice &slice;
    std::span<const uint8_t> unit;
    std::span<const uint8_t> payload;
    size_t length_bytes = 0;
  };

  std::unique_ptr<H265ChunkCoder> NewCoder() const;
  // Whether it was stored without a look at it before. If not, nothing was
  // changed.
  absl::StatusOr<bool> SliceAtOnce(H265Stream &stream, const Next &next);
  // What follows once the chunk's coder has the slice.
  void Take(H265Stream &stream, const Next &next, Kept kept);
  // Drops what the chunk's coder has of a slice that was not taken.
  absl::Status Undo();
  // Begins anew what is said of the chunk's slices, if it is another chunk.
  void SeeChunk();

  const H265PackOptions options_;
  SliceChunks<H265ChunkCoder> chunks_;
  // Those of the chunk with this number, unless it has too many.
  std::vector<Kept> kept_;
  uint64_t kept_of_ = 0;
  // Whether the next slice is looked at before it is stored.
  bool looks_first_ = false;
  H265SliceChecker checker_;
  // Whether slices were stored that this did not see.
  bool is_behind_ = false;
  // Look() works in this.
  H265Picture picture_;
};

// The file, from the rest and the record. It has no parameters.
std::unique_ptr<const Function> H265PackAt(H265Level level);
// Both, by names of their own, for AllFunctions.
std::unique_ptr<const Function> H265PackFunction();
std::unique_ptr<const Function> H265FastPackFunction();

}  // namespace refold

#endif  // REFOLD_H265_PACK_H_
