// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The chunks of a file with video, of which a record has the slices and another
// file has the rest (refold/h264_pack.h and refold/h265_pack.h).
//
// The record of all chunks is each parameter set that a slice needs: the type
// of its unit and its payload. That of a chunk is nothing if it has no slice.
// Otherwise it is what a coder of SliceItems writes: slices, each with the
// numbers of its sets.
#ifndef REFOLD_SLICE_CHUNKS_H_
#define REFOLD_SLICE_CHUNKS_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/encoding.h"

namespace refold {

// Longer sets stay in the rest, and so do slices with more zeros behind them.
inline constexpr size_t kMostSliceSet = 4096;
inline constexpr size_t kMostSliceZeros = 4096;
// How many sets a record may have.
inline constexpr size_t kMostSliceSets = 4096;
inline constexpr size_t kMostLengthBytes = 4;

absl::Status DamagedSlices();

struct WrittenSlices {
  // How long the two files are.
  uint64_t rest = 0;
  uint64_t record = 0;
  // How many slices are in the record, and how many bytes of the file they are.
  uint64_t slices = 0;
  uint64_t slice_bytes = 0;
};

// Appends a unit behind `length_bytes` bytes that say how long it is, the
// highest first. `header` is what stands before its payload.
void AppendUnit(std::span<const uint8_t> header,
                std::span<const uint8_t> payload, size_t length_bytes,
                std::vector<uint8_t> &out);

// Writes the rest and the record of a file that it gets from the first byte to
// the last, except for what chunks have of their slices.
class SliceChunkFiles {
 public:
  // `rest` and `record` are empty files, and must outlive this.
  SliceChunkFiles(const bedrock::FileDescriptor &rest,
                  const bedrock::FileDescriptor &record)
      : rest_file_(rest), table_(record) {}

  // The number of a set in the file's record. nullopt if there is no room for
  // more.
  std::optional<uint32_t> NumberOf(uint32_t unit_type,
                                   const std::vector<uint8_t> &payload);
  // The same of one that was numbered before, and otherwise nullopt.
  std::optional<uint32_t> Find(uint32_t unit_type,
                               const std::vector<uint8_t> &payload) const;
  // A chunk of `packed`, of which `rest` is not in `record`.
  absl::Status Add(std::span<const uint8_t> packed,
                   std::span<const uint8_t> rest, std::string_view record);
  // The last chunk had `slices` slices, of `bytes` bytes.
  void Count(uint64_t slices, uint64_t bytes) {
    written_.slices += slices;
    written_.slice_bytes += bytes;
  }
  absl::StatusOr<WrittenSlices> Finish();

 private:
  const bedrock::FileDescriptor &rest_file_;
  ChunkTableWriter table_;
  WrittenSlices written_;
  // The type and payload of each set that a slice needed, and its number.
  absl::flat_hash_map<std::pair<uint32_t, std::string>, uint32_t> set_numbers_;
  std::string sets_record_;
};

// Collects the chunk that comes next. `Coder` is one of SliceItems.
template <class Coder>
class SliceChunks {
 public:
  // A chunk without a slice in sight ends after `most` bytes. All of one whose
  // record would be longer than `most_record` is rest.
  SliceChunks(size_t most, size_t most_record,
              const bedrock::FileDescriptor &rest,
              const bedrock::FileDescriptor &record)
      : most_(most), most_record_(most_record), files_(rest, record) {}

  SliceChunkFiles &files() { return files_; }
  // How many bytes of the file the chunk has so far.
  size_t size() const { return packed_.size(); }
  std::span<const uint8_t> packed() const { return packed_; }
  // How many chunks ended before it.
  uint64_t number() const { return number_; }
  // That of the chunk, or nullptr before its first slice.
  Coder *coder() { return coder_.get(); }

  // What comes next in the file and is no slice.
  absl::Status Rest(std::span<const uint8_t> bytes) {
    while (!bytes.empty()) {
      if (packed_.size() >= most_) RETURN_IF_ERROR(End());
      std::span<const uint8_t> part =
          bytes.first(std::min(bytes.size(), most_ - packed_.size()));
      packed_.insert(packed_.end(), part.begin(), part.end());
      rest_.insert(rest_.end(), part.begin(), part.end());
      gap_ += static_cast<uint32_t>(part.size());
      bytes = bytes.subspan(part.size());
    }
    return absl::OkStatus();
  }

  // How many bytes of rest are between the last slice and what comes next.
  uint32_t gap() const { return gap_; }
  // Takes back a slice that was begun and not ended. `coder` has written those
  // before it, or is nullptr if there are none.
  void Undo(std::unique_ptr<Coder> coder) { coder_ = std::move(coder); }

  // Begins the items of a slice with where it is. `make` gives a coder for a
  // chunk that has none.
  template <class Make>
  Coder &BeginSlice(Make make) {
    if (coder_ == nullptr) coder_ = make();
    coder_->IsSlice(true);
    coder_->Gap(gap_);
    return *coder_;
  }
  // Ends them.
  void EndSlice(std::span<const uint8_t> header,
                std::span<const uint8_t> payload, size_t length_bytes) {
    size_t before = packed_.size();
    AppendUnit(header, payload, length_bytes, packed_);
    gap_ = 0;
    ++slices_;
    slice_bytes_ += packed_.size() - before - length_bytes;
  }

  // Ends the chunk.
  absl::Status End() {
    std::string record;
    if (coder_ != nullptr) {
      coder_->IsSlice(false);
      std::vector<uint8_t> items = coder_->Finish();
      record.assign(items.begin(), items.end());
    }
    if (record.size() > most_record_) {
      RETURN_IF_ERROR(files_.Add(packed_, packed_, ""));
    } else {
      RETURN_IF_ERROR(files_.Add(packed_, rest_, record));
      files_.Count(slices_, slice_bytes_);
    }
    packed_.clear();
    rest_.clear();
    gap_ = 0;
    ++number_;
    slices_ = 0;
    slice_bytes_ = 0;
    coder_ = nullptr;
    return absl::OkStatus();
  }

 private:
  const size_t most_;
  const size_t most_record_;
  SliceChunkFiles files_;
  uint64_t number_ = 0;
  // The chunk's bytes, those of them that are rest, how many of these are not
  // yet in the record, its slices, and the record.
  std::vector<uint8_t> packed_;
  std::vector<uint8_t> rest_;
  uint32_t gap_ = 0;
  uint64_t slices_ = 0;
  uint64_t slice_bytes_ = 0;
  std::unique_ptr<Coder> coder_;
};

// Each set of the file, read by itself. `Sets` is H264ParameterSets or
// H265ParameterSets, and `types` those of units that are sets.
template <class Sets>
absl::StatusOr<std::vector<Sets>> DecodeSliceSets(
    std::string_view record, std::span<const uint32_t> types) {
  std::vector<Sets> sets;
  Decoder decoder = {.left = record};
  while (!decoder.left.empty()) {
    uint64_t type = decoder.ShortNumber();
    std::string_view payload = decoder.Text();
    if (!decoder.ok || std::ranges::find(types, type) == types.end() ||
        payload.size() > kMostSliceSet || sets.size() == kMostSliceSets) {
      return DamagedSlices();
    }
    sets.emplace_back().Read(static_cast<uint32_t>(type),
                             bedrock::BlobOf(payload));
  }
  return sets;
}

// Makes a chunk of its rest and what `coder` reads. `make` appends the next
// slice to what it is given.
template <class Coder, class Make>
absl::StatusOr<std::vector<uint8_t>> RebuildSliceChunk(
    const Chunk &chunk, std::span<const uint8_t> rest, Coder &coder,
    Make make) {
  std::vector<uint8_t> packed;
  while (coder.IsSlice(false)) {
    uint32_t gap = coder.Gap(0);
    if (gap > rest.size()) return DamagedSlices();
    packed.insert(packed.end(), rest.begin(), rest.begin() + gap);
    rest = rest.subspan(gap);
    RETURN_IF_ERROR(make(packed));
    if (packed.size() > chunk.packed_size) return DamagedSlices();
  }
  packed.insert(packed.end(), rest.begin(), rest.end());
  return packed;
}

// The two sets that a slice needs, by their numbers in the file.
template <class Sets, class Coder>
absl::StatusOr<Sets> ReadSetsOfSlice(const std::vector<Sets> &all,
                                     Coder &coder) {
  Sets sets;
  for (uint32_t number : {coder.SequenceNumber(0), coder.PictureNumber(0)}) {
    if (number >= all.size()) return DamagedSlices();
    sets.Take(all[number]);
  }
  return sets;
}

}  // namespace refold

#endif  // REFOLD_SLICE_CHUNKS_H_
