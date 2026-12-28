// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A file with H.264 video, made again from the rest of the file and a record of
// its slices in less than they take (refold/h264_model.h). What the file is
// does not matter here: whoever reads its format says where the units are.
#ifndef REFOLD_H264_PACK_H_
#define REFOLD_H264_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/pieces.h"
#include "refold/h264_headers.h"
#include "refold/h264_slice.h"

namespace refold {

struct H264PackOptions {
  // A chunk ends before the first picture that begins after so many bytes of
  // the file, or at the latest after four times as many. This is no part of how
  // chunks are stored. A read makes a whole chunk, and each chunk begins to
  // learn anew.
  size_t usual_chunk = 500'000;
  // For H264DeepPackFunction() and not H264PackFunction(). It stores all that
  // H264DeepModel knows, in less, and is some twenty times slower both ways.
  bool is_deep = false;
  // For the deep archive, how many bytes of contexts each chunk's coder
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
class H264PackWriter {
 public:
  struct Written {
    // How long the two files are.
    uint64_t rest = 0;
    uint64_t record = 0;
    // How many slices are in the record, and how many bytes of the file they
    // are.
    uint64_t slices = 0;
    uint64_t slice_bytes = 0;
  };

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
  // The number of a set in the file's record. nullopt if there is no room for
  // more.
  std::optional<uint32_t> NumberOf(uint32_t unit_type,
                                   const std::vector<uint8_t> &payload);
  absl::Status EndChunk();

  const H264PackOptions options_;
  const bedrock::FileDescriptor &rest_file_;
  ChunkTableWriter table_;
  Written written_;
  // The type and payload of each set that a slice needed, and its number.
  absl::flat_hash_map<std::pair<uint32_t, std::string>, uint32_t> set_numbers_;
  std::string sets_record_;
  // The chunk that is being collected: its bytes, those of them that are rest,
  // how many of these are not yet in the record, and the record. It has no
  // record before its first slice.
  std::vector<uint8_t> packed_;
  std::vector<uint8_t> rest_;
  uint32_t gap_ = 0;
  std::unique_ptr<H264ChunkCoder> chunk_;
};

// "h264-pack": the file, from the rest and the record. It has no parameters.
std::shared_ptr<const Function> H264PackFunction();
// "h264-deep-pack": the same for the deep archive.
std::shared_ptr<const Function> H264DeepPackFunction();

}  // namespace refold

#endif  // REFOLD_H264_PACK_H_
