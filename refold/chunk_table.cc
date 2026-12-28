// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chunk_table.h"

#include <sys/types.h>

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

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/sdk.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

// The file is the records, the table, the table's size and the hash of the
// last two.
constexpr uint64_t kNumberBytes = 8;
constexpr uint64_t kHashBytes = 32;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a packer's choices");
}

uint32_t Crc32Of(std::span<const uint8_t> bytes) {
  Crc32 crc32;
  crc32.Update(bytes);
  return crc32.value();
}

}  // namespace

bool IsPackedOf(const Chunk &chunk, std::span<const uint8_t> bytes) {
  return bytes.size() == chunk.packed_size &&
         Crc32Of(bytes) == chunk.packed_crc32;
}

namespace {

class ChunkedBytes : public Bytes {
 public:
  ChunkedBytes(std::shared_ptr<const ChunkTable> table,
               std::unique_ptr<ChunkRebuilder> rebuilder,
               std::shared_ptr<SharedBlocks> kept)
      : table_(std::move(table)),
        kept_(std::move(kept)),
        owner_(kept_->NewOwner()),
        rebuilder_(std::move(rebuilder)) {
    uint64_t end = 0;
    for (const Chunk &chunk : table_->chunks()) {
      ends_.push_back(end += chunk.packed_size);
    }
  }

  ~ChunkedBytes() override { kept_->Drop(owner_); }

  uint64_t size() const override { return ends_.empty() ? 0 : ends_.back(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    // As Join reads its parts, which is proven (refold/core/proof).
    JoinedRead read = {.offset = offset, .left = out.size()};
    for (size_t index = FindPart(ends_, offset); read.left != 0; ++index) {
      JoinedRead::Turn turn =
          read.Step(index == 0 ? 0 : ends_[index - 1], ends_[index]);
      ASSIGN_OR_RETURN(SharedBlocks::Block packed, Get(index));
      std::ranges::copy(
          std::span<const uint8_t>(*packed).subspan(turn.from, turn.count),
          out.begin());
      out = out.subspan(turn.count);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, 1));
    size_t index = FindPart(ends_, offset);
    std::vector<uint64_t> parts = {index == 0 ? 0 : ends_[index - 1]};
    for (; index < ends_.size() && parts.size() <= most; ++index) {
      parts.push_back(ends_[index]);
    }
    return parts;
  }

 private:
  // Two readers of one chunk wait for the one that makes it.
  absl::StatusOr<SharedBlocks::Block> Get(size_t index) const {
    absl::MutexLock lock(mutex_);
    SharedBlocks::Block found = kept_->Find(owner_, index);
    if (found != nullptr) return found;
    const Chunk &chunk = table_->chunks()[index];
    ASSIGN_OR_RETURN(std::vector<uint8_t> made, rebuilder_->Rebuild(index));
    if (!IsPackedOf(chunk, made)) {
      return absl::DataLossError("Packed bytes did not come out as they were");
    }
    auto packed = std::make_shared<const std::vector<uint8_t>>(std::move(made));
    kept_->Keep(owner_, index, packed);
    return packed;
  }

  std::shared_ptr<const ChunkTable> table_;
  std::shared_ptr<SharedBlocks> kept_;
  uint64_t owner_;
  // Where each chunk ends in the packed bytes.
  std::vector<uint64_t> ends_;
  mutable absl::Mutex mutex_;
  std::unique_ptr<ChunkRebuilder> rebuilder_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace

ChunkRebuilder::~ChunkRebuilder() = default;

absl::Status ChunkTableWriter::Write(std::string_view bytes) {
  while (!bytes.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(out_, bytes.data(), bytes.size(),
                                               static_cast<off_t>(size_)));
    size_ += count;
    bytes.remove_prefix(count);
  }
  return absl::OkStatus();
}

absl::Status ChunkTableWriter::Add(uint64_t contents_offset,
                                   uint64_t contents_size,
                                   std::span<const uint8_t> packed,
                                   std::string_view record) {
  if (packed.empty()) return absl::InvalidArgumentError("An empty chunk");
  chunks_.push_back({.contents_offset = contents_offset,
                     .contents_size = contents_size,
                     .packed_size = packed.size(),
                     .packed_crc32 = Crc32Of(packed),
                     .record_size = record.size()});
  return Write(record);
}

absl::StatusOr<uint64_t> ChunkTableWriter::Finish(
    std::string_view file_record) {
  std::string table;
  AppendText(table, file_record);
  uint64_t contents_end = 0;
  for (const Chunk &chunk : chunks_) {
    AppendDistance(table, contents_end, chunk.contents_offset);
    AppendShortNumber(table, chunk.contents_size);
    AppendShortNumber(table, chunk.packed_size);
    AppendShortNumber(table, chunk.record_size);
    AppendShortNumber(table, chunk.packed_crc32);
    contents_end = chunk.contents_offset + chunk.contents_size;
  }
  AppendNumber(table, table.size());
  AppendHash(table);
  RETURN_IF_ERROR(Write(table));
  return size_;
}

absl::StatusOr<std::shared_ptr<const ChunkTable>> ChunkTable::Open(
    std::shared_ptr<const Bytes> contents,
    std::shared_ptr<const Bytes> record) {
  constexpr uint64_t kEndBytes = kNumberBytes + kHashBytes;
  if (record->size() < kEndBytes) return Damaged();
  uint64_t most = record->size() - kEndBytes;
  std::vector<uint8_t> size_bytes(kNumberBytes);
  RETURN_IF_ERROR(record->ReadAt(most, size_bytes));
  std::string size_text(size_bytes.begin(), size_bytes.end());
  uint64_t table_size = Decoder{.left = size_text}.Number();
  if (table_size > most) return Damaged();
  std::vector<uint8_t> bytes(table_size + kEndBytes);
  RETURN_IF_ERROR(record->ReadAt(most - table_size, bytes));
  std::string text(bytes.begin(), bytes.end());
  std::string_view table = text;
  if (!TakeHash(table)) return Damaged();
  table.remove_suffix(kNumberBytes);

  // The constructor is private.
  std::shared_ptr<ChunkTable> opened(new ChunkTable);
  uint64_t contents_end = 0;
  uint64_t packed_end = 0;
  uint64_t record_end = 0;
  Decoder decoder = {.left = table};
  opened->file_record_ = std::string(decoder.Text());
  while (!decoder.left.empty()) {
    Chunk chunk;
    chunk.contents_offset = decoder.Place(contents_end);
    chunk.contents_size = decoder.ShortNumber();
    chunk.packed_size = decoder.ShortNumber();
    chunk.record_size = decoder.ShortNumber();
    chunk.packed_crc32 = static_cast<uint32_t>(decoder.ShortNumber());
    std::optional<uint64_t> end = EndOfPart(packed_end, chunk.packed_size);
    if (!decoder.ok || !end.has_value() || chunk.packed_size == 0 ||
        !InRange(contents->size(), chunk.contents_offset,
                 chunk.contents_size) ||
        !InRange(most - table_size, record_end, chunk.record_size)) {
      return Damaged();
    }
    packed_end = *end;
    opened->record_offsets_.push_back(record_end);
    record_end += chunk.record_size;
    contents_end = chunk.contents_offset + chunk.contents_size;
    opened->chunks_.push_back(chunk);
  }
  if (!decoder.ok) return Damaged();
  opened->contents_ = std::move(contents);
  opened->record_ = std::move(record);
  return opened;
}

absl::StatusOr<std::string> ChunkTable::RecordOf(size_t index) const {
  std::vector<uint8_t> bytes(chunks_[index].record_size);
  RETURN_IF_ERROR(record_->ReadAt(record_offsets_[index], bytes));
  return std::string(bytes.begin(), bytes.end());
}

std::shared_ptr<const Bytes> RebuiltChunks(
    std::shared_ptr<const ChunkTable> table,
    std::unique_ptr<ChunkRebuilder> rebuilder,
    std::shared_ptr<SharedBlocks> kept) {
  return std::make_shared<ChunkedBytes>(std::move(table), std::move(rebuilder),
                                        std::move(kept));
}

}  // namespace refold
