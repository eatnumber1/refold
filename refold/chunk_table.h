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
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/shared_blocks.h"

namespace refold {

struct Chunk {
  // What it packs, as a place in the contents.
  uint64_t contents_offset = 0;
  uint64_t contents_size = 0;
  uint64_t packed_size = 0;
  uint32_t packed_crc32 = 0;
  uint64_t record_size = 0;
};

// Whether these are the packed bytes of the chunk, by their size and CRC-32.
bool IsPackedOf(const Chunk &chunk, std::span<const uint8_t> bytes);

// Writes the records of the chunks, and the table of them.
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
  std::vector<Chunk> chunks_;
};

// What the writer wrote, and the contents that it was written for.
class ChunkTable {
 public:
  // kDataLoss unless the table and the file record are as they were written.
  static absl::StatusOr<std::shared_ptr<const ChunkTable>> Open(
      std::shared_ptr<const Bytes> contents,
      std::shared_ptr<const Bytes> record);

  const Bytes &contents() const { return *contents_; }
  std::span<const Chunk> chunks() const { return chunks_; }
  std::string_view file_record() const { return file_record_; }
  // Of the chunk with this index. It may be damaged, as the contents may.
  absl::StatusOr<std::string> RecordOf(size_t index) const;

 private:
  ChunkTable() = default;

  std::shared_ptr<const Bytes> contents_;
  std::shared_ptr<const Bytes> record_;
  std::vector<Chunk> chunks_;
  std::vector<uint64_t> record_offsets_;
  std::string file_record_;
};

// Makes the packed bytes of the chunks. It is used by one thread at a time, in
// any order, and may keep what helps with the chunk after the last one.
class ChunkRebuilder {
 public:
  virtual ~ChunkRebuilder();
  virtual absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) = 0;
};

// The packed bytes of all the chunks. Those that were made last are kept in
// `kept`, so a Function that gives this keeps work. A chunk that comes out with
// another size or CRC-32 is kDataLoss.
std::shared_ptr<const Bytes> RebuiltChunks(
    std::shared_ptr<const ChunkTable> table,
    std::unique_ptr<ChunkRebuilder> rebuilder,
    std::shared_ptr<SharedBlocks> kept);

}  // namespace refold

#endif  // REFOLD_CHUNK_TABLE_H_
