// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Packed bytes that are made again in chunks, from contents and from a record
// of what else each chunk takes. Any chunk can be made without the others, so a
// read costs the same wherever it is (DESIGN.md, "Constant cost"). What a
// chunk's record says is only for the packer's format to know.
#ifndef REFOLD_CHUNK_TABLE_H_
#define REFOLD_CHUNK_TABLE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_places.h"
#include "refold/core/bytes.h"
#include "refold/shared_blocks.h"

namespace refold {

// Its places are those of its packed bytes among those of all chunks, of what
// it packs in the contents, and of its own record in the file.
struct Chunk : ChunkPlaces {
  uint32_t packed_crc32 = 0;
};

// Whether these are the packed bytes of the chunk, by their size and CRC-32.
bool IsPackedOf(const Chunk &chunk, std::span<const uint8_t> bytes);

// Writes the records of the chunks, and the table of them. The table is in
// groups of a few chunks, and a list says where each begins, so that a reader
// finds a chunk without the others.
class ChunkTableWriter {
 public:
  // `out` is an empty file, and must outlive the writer.
  explicit ChunkTableWriter(const bedrock::FileDescriptor &out) : out_(out) {}

  // The next chunk, which makes the bytes after those of the one before it.
  // They are `packed`, one or more.
  absl::Status Add(uint64_t contents_offset, uint64_t contents_size,
                   std::span<const uint8_t> packed, std::string_view record);
  // `file_record` is what the format has to say about all of them. Returns how
  // many bytes were written. Nothing may follow.
  absl::StatusOr<uint64_t> Finish(std::string_view file_record);

 private:
  absl::Status Write(std::string_view bytes);

  const bedrock::FileDescriptor &out_;
  uint64_t size_ = 0;
  uint64_t packed_size_ = 0;
  std::vector<Chunk> chunks_;
};

// What the writer wrote, and the contents that it was written for. Threads may
// use it at the same time. What is damaged is kDataLoss for those that need it.
class ChunkTable {
 public:
  // Reads what the table says of all chunks together. Both must outlive it. No
  // chunk may pack contents if there are none.
  static absl::StatusOr<std::unique_ptr<const ChunkTable>> Open(
      const Bytes *absl_nullable contents, const Bytes &record);

  // If there are any.
  const Bytes &contents() const { return *contents_; }
  std::string_view file_record() const { return file_record_; }
  // How many chunks there are.
  uint64_t count() const { return count_; }
  uint64_t packed_size() const { return packed_size_; }

  // `index` is less than count().
  absl::StatusOr<Chunk> ChunkAt(uint64_t index) const;
  // The index of the chunk with this one of the packed bytes. `offset` is less
  // than packed_size().
  absl::StatusOr<uint64_t> Find(uint64_t offset) const;
  // Of the chunk, which came from here. It may be damaged, as the contents may.
  absl::StatusOr<std::string> RecordOf(const Chunk &chunk) const;

 private:
  // Some chunks one after another. Not empty.
  struct Group {
    uint64_t first = 0;
    std::vector<Chunk> chunks;
  };

  ChunkTable(const Bytes *absl_nullable contents, const Bytes &record)
      : contents_(contents), record_(record) {}

  // What the list says of a group: where its packed bytes begin, and where it
  // begins in the file. `index` may be one behind the last, for the end of it.
  struct Place {
    uint64_t packed_offset = 0;
    uint64_t offset = 0;
  };
  absl::StatusOr<Place> PlaceOf(uint64_t index) const;
  absl::StatusOr<Group> ReadGroup(uint64_t index) const;
  // Calls `use` with the group, which may be gone afterwards.
  absl::Status UseGroup(uint64_t index,
                        absl::FunctionRef<void(const Group &)> use) const;

  const Bytes *absl_nullable contents_;
  const Bytes &record_;
  std::string file_record_;
  uint64_t count_ = 0;
  uint64_t packed_size_ = 0;
  // Where the records end and the groups begin.
  uint64_t records_end_ = 0;
  ChunkTableLayout layout_;
  mutable absl::Mutex mutex_;
  // The one that was read last.
  mutable std::optional<Group> last_ ABSL_GUARDED_BY(mutex_);
};

// Makes the packed bytes of the chunks. It is used by one thread at a time, in
// any order, and may keep what helps with the chunk after the last one.
class ChunkRebuilder {
 public:
  virtual ~ChunkRebuilder();
  virtual absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) = 0;
};

// The packed bytes of all the chunks. Those that were made last are kept in
// `kept`, which must outlive this, so a Function that gives this keeps work. A
// chunk that comes out with another size or CRC-32 is kDataLoss. `rebuilder`
// may read `table`.
std::unique_ptr<const Bytes> RebuiltChunks(
    std::unique_ptr<const ChunkTable> table,
    std::unique_ptr<ChunkRebuilder> rebuilder, SharedBlocks &kept);

}  // namespace refold

#endif  // REFOLD_CHUNK_TABLE_H_
