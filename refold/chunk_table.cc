// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chunk_table.h"

#include <sys/types.h>

#include <algorithm>
#include <array>
#include <bit>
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
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_places.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/recipe.h"
#include "refold/sdk.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

// The file is
//
// - the records of the chunks,
// - the groups of the table, each with a CRC-32 at the end, of the place of its
//   packed bytes and of itself,
// - the list: for each group but the first, two numbers that say where its
//   packed bytes begin, and where it does in the file,
// - the head, which is about all chunks, its size, and the hash of the two.
constexpr uint64_t kNumberBytes = sizeof(NumberBytes);
constexpr uint64_t kHashBytes = 32;
static_assert(kGroupPlaceBytes == 2 * kNumberBytes);
constexpr uint64_t kCrcBytes = 4;
// More than any group takes: 2 numbers of up to 10 bytes, 5 for each chunk
// and the CRC-32.
constexpr uint64_t kMostGroupBytes = 512;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a packer's choices");
}

uint32_t Crc32Of(std::span<const uint8_t> bytes) {
  Crc32 crc32;
  crc32.Update(bytes);
  return crc32.value();
}

// What stands behind a group. It is also of what the list says of it, which has
// no other checksum.
std::string CheckOf(uint64_t packed_offset, std::string_view group) {
  std::string checked;
  AppendNumber(checked, packed_offset);
  checked += group;
  NumberBytes crc32 = BytesOfNumber(Crc32Of(bedrock::BlobOf(checked)));
  return {crc32.data(), kCrcBytes};
}

absl::StatusOr<std::string> TextAt(const Bytes &bytes, uint64_t offset,
                                   uint64_t size) {
  if (!InRange(bytes.size(), offset, size)) return Damaged();
  absl::FixedArray<uint8_t> text(size);
  RETURN_IF_ERROR(bytes.ReadAt(offset, std::span<uint8_t>(text)));
  return std::string(text.begin(), text.end());
}

}  // namespace

bool IsPackedOf(const Chunk &chunk, std::span<const uint8_t> bytes) {
  return bytes.size() == chunk.packed_size &&
         Crc32Of(bytes) == chunk.packed_crc32;
}

namespace {

class ChunkedBytes : public Bytes {
 public:
  ChunkedBytes(std::unique_ptr<const ChunkTable> table,
               std::unique_ptr<ChunkRebuilder> rebuilder, SharedBlocks &kept)
      : table_(std::move(table)),
        kept_(kept),
        owner_(kept_.NewOwner()),
        rebuilder_(std::move(rebuilder)) {}

  ~ChunkedBytes() override { kept_.Drop(owner_); }

  uint64_t size() const override { return table_->packed_size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    if (out.empty()) return absl::OkStatus();
    ASSIGN_OR_RETURN(uint64_t index, table_->Find(offset));
    // As Join reads its parts, which is proven (refold/core/proof).
    JoinedRead read = {.offset = offset, .left = out.size()};
    for (; read.left != 0; ++index) {
      if (index == table_->count()) return Damaged();
      ASSIGN_OR_RETURN(Chunk chunk, table_->ChunkAt(index));
      uint64_t end = chunk.packed_offset + chunk.packed_size;
      if (read.offset < chunk.packed_offset || read.offset >= end) {
        return Damaged();
      }
      JoinedRead::Turn turn = read.Step(chunk.packed_offset, end);
      RETURN_IF_ERROR(
          ReadChunk(index, chunk, turn.from, out.first(turn.count)));
      out = out.subspan(turn.count);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, 1));
    ASSIGN_OR_RETURN(uint64_t index, table_->Find(offset));
    ASSIGN_OR_RETURN(Chunk first, table_->ChunkAt(index));
    std::vector<uint64_t> parts = {first.packed_offset,
                                   first.packed_offset + first.packed_size};
    while (++index < table_->count() && parts.size() <= most) {
      absl::StatusOr<Chunk> next = table_->ChunkAt(index);
      if (next.ok()) {
        parts.push_back(next->packed_offset + next->packed_size);
      } else {
        // Whoever reads there gets the error. The parts before it are right.
        break;
      }
    }
    return parts;
  }

 private:
  // Two readers of one chunk wait for the one that makes it.
  absl::Status ReadChunk(uint64_t index, const Chunk &chunk, uint64_t from,
                         std::span<uint8_t> out) const {
    absl::MutexLock lock(mutex_);
    if (kept_.Read(owner_, index, from, out)) return absl::OkStatus();
    ASSIGN_OR_RETURN(std::vector<uint8_t> made, rebuilder_->Rebuild(index));
    if (!IsPackedOf(chunk, made)) {
      return absl::DataLossError("Packed bytes did not come out as they were");
    }
    std::ranges::copy(std::span<const uint8_t>(made).subspan(from, out.size()),
                      out.begin());
    kept_.Keep(owner_, index, std::move(made));
    return absl::OkStatus();
  }

  std::unique_ptr<const ChunkTable> table_;
  SharedBlocks &kept_;
  uint64_t owner_;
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
  chunks_.push_back({{.packed_offset = packed_size_,
                      .packed_size = packed.size(),
                      .contents_offset = contents_offset,
                      .contents_size = contents_size,
                      .record_offset = size_,
                      .record_size = record.size()},
                     Crc32Of(packed)});
  packed_size_ += packed.size();
  return Write(record);
}

absl::StatusOr<uint64_t> ChunkTableWriter::Finish(
    std::string_view file_record) {
  uint64_t records_end = size_;
  std::string list;
  for (size_t first = 0; first < chunks_.size(); first += kGroupChunks) {
    const Chunk &begin = chunks_[first];
    if (first != 0) {
      AppendNumber(list, begin.packed_offset);
      AppendNumber(list, size_);
    }
    std::string group;
    AppendShortNumber(group, first);
    AppendShortNumber(group, begin.record_offset);
    // The first one says how far it is from the front.
    ChunkEnds before = {.packed = begin.packed_offset,
                        .contents = 0,
                        .records = begin.record_offset};
    for (const Chunk &chunk : std::span(chunks_).subspan(first).first(
             std::min<size_t>(kGroupChunks, chunks_.size() - first))) {
      ChunkNumbers numbers = NumbersOf(before, chunk);
      AppendShortNumber(group, numbers.distance);
      AppendShortNumber(group, numbers.contents_size);
      AppendShortNumber(group, numbers.packed_size);
      AppendShortNumber(group, numbers.record_size);
      AppendShortNumber(group, chunk.packed_crc32);
      before = EndsOf(chunk);
    }
    group += CheckOf(begin.packed_offset, group);
    RETURN_IF_ERROR(Write(group));
  }
  std::string head;
  AppendText(head, file_record);
  AppendShortNumber(head, chunks_.size());
  AppendShortNumber(head, packed_size_);
  AppendShortNumber(head, records_end);
  AppendNumber(head, head.size());
  AppendHash(head);
  RETURN_IF_ERROR(Write(list));
  RETURN_IF_ERROR(Write(head));
  return size_;
}

absl::StatusOr<std::unique_ptr<const ChunkTable>> ChunkTable::Open(
    const Bytes *absl_nullable contents, const Bytes &record) {
  constexpr uint64_t kEndBytes = kNumberBytes + kHashBytes;
  if (record.size() < kEndBytes) return Damaged();
  uint64_t head_end = record.size() - kEndBytes;
  ASSIGN_OR_RETURN(std::string size_text,
                   TextAt(record, head_end, kNumberBytes));
  uint64_t head_size = Decoder{.left = size_text}.Number();
  if (head_size > head_end) return Damaged();
  ASSIGN_OR_RETURN(std::string text,
                   TextAt(record, head_end - head_size, head_size + kEndBytes));
  std::string_view head = text;
  if (!TakeHash(head)) return Damaged();
  head.remove_suffix(kNumberBytes);

  // The constructor is private.
  std::unique_ptr<ChunkTable> opened(new ChunkTable(contents, record));
  Decoder decoder = {.left = head};
  opened->file_record_ = std::string(decoder.Text());
  opened->count_ = decoder.ShortNumber();
  opened->packed_size_ = decoder.ShortNumber();
  opened->records_end_ = decoder.ShortNumber();
  std::optional<ChunkTableLayout> layout = LayoutOfChunks(
      opened->count_, opened->records_end_, head_end - head_size);
  if (!decoder.ok || !decoder.left.empty() || !layout.has_value() ||
      (opened->count_ == 0) != (opened->packed_size_ == 0)) {
    return Damaged();
  }
  opened->layout_ = *layout;
  return opened;
}

absl::StatusOr<ChunkTable::Place> ChunkTable::PlaceOf(uint64_t index) const {
  if (index == 0) return Place{.packed_offset = 0, .offset = records_end_};
  if (index == layout_.groups) {
    return Place{.packed_offset = packed_size_, .offset = layout_.groups_end};
  }
  // Not a string, as a search takes several of these.
  std::array<uint8_t, kGroupPlaceBytes> bytes;
  RETURN_IF_ERROR(record_.ReadAt(PlaceInList(layout_, index), bytes));
  auto text = std::bit_cast<std::array<char, kGroupPlaceBytes>>(bytes);
  Decoder decoder = {.left = std::string_view(text.data(), text.size())};
  uint64_t packed_offset = decoder.Number();
  return Place{.packed_offset = packed_offset, .offset = decoder.Number()};
}

absl::StatusOr<ChunkTable::Group> ChunkTable::ReadGroup(uint64_t index) const {
  ASSIGN_OR_RETURN(Place begin, PlaceOf(index));
  ASSIGN_OR_RETURN(Place end, PlaceOf(index + 1));
  // Far too many if it ends before it begins.
  uint64_t size = end.offset - begin.offset;
  if (size < kCrcBytes || size > kMostGroupBytes) return Damaged();
  ASSIGN_OR_RETURN(std::string bytes, TextAt(record_, begin.offset, size));
  std::string_view text = bytes;
  std::string_view crc32 = text.substr(text.size() - kCrcBytes);
  text.remove_suffix(kCrcBytes);
  if (crc32 != CheckOf(begin.packed_offset, text)) return Damaged();

  Group group;
  Decoder decoder = {.left = text};
  group.first = decoder.ShortNumber();
  // The first one says how far it is from the front.
  ChunkEnds before = {.packed = begin.packed_offset,
                      .contents = 0,
                      .records = decoder.ShortNumber()};
  const ChunkEnds most = {
      .packed = end.packed_offset,
      .contents = contents_ == nullptr ? 0 : contents_->size(),
      .records = records_end_};
  // The list may lead to another group.
  if (group.first != index * kGroupChunks) return Damaged();
  uint64_t count = std::min(kGroupChunks, count_ - group.first);
  for (uint64_t i = 0; i < count; ++i) {
    ChunkNumbers numbers = {.distance = decoder.ShortNumber(),
                            .contents_size = decoder.ShortNumber(),
                            .packed_size = decoder.ShortNumber(),
                            .record_size = decoder.ShortNumber()};
    std::optional<ChunkPlaces> chunk = PlacesOf(before, most, numbers);
    if (!chunk.has_value()) return Damaged();
    group.chunks.push_back(
        {*chunk, static_cast<uint32_t>(decoder.ShortNumber())});
    before = EndsOf(*chunk);
  }
  if (!decoder.ok || !decoder.left.empty() || before.packed != most.packed) {
    return Damaged();
  }
  return group;
}

absl::Status ChunkTable::UseGroup(
    uint64_t index, absl::FunctionRef<void(const Group &)> use) const {
  {
    absl::MutexLock lock(mutex_);
    if (last_.has_value() && last_->first == index * kGroupChunks) {
      use(*last_);
      return absl::OkStatus();
    }
  }
  ASSIGN_OR_RETURN(Group group, ReadGroup(index));
  use(group);
  absl::MutexLock lock(mutex_);
  last_ = std::move(group);
  return absl::OkStatus();
}

absl::StatusOr<Chunk> ChunkTable::ChunkAt(uint64_t index) const {
  Chunk chunk;
  RETURN_IF_ERROR(UseGroup(index / kGroupChunks, [&](const Group &group) {
    chunk = group.chunks[index % kGroupChunks];
  }));
  return chunk;
}

absl::StatusOr<uint64_t> ChunkTable::Find(uint64_t offset) const {
  // The search of FindPart, which is proven, for the first group that ends
  // beyond it.
  PartRange range = {.first = 0, .last = layout_.groups - 1};
  while (range.first != range.last) {
    ASSIGN_OR_RETURN(Place end, PlaceOf(Middle(range) + 1));
    range = Narrow(range, end.packed_offset > offset);
  }
  std::optional<uint64_t> index;
  RETURN_IF_ERROR(UseGroup(range.first, [&](const Group &group) {
    auto found = std::ranges::find_if(group.chunks, [&](const Chunk &chunk) {
      return offset < chunk.packed_offset + chunk.packed_size;
    });
    if (found == group.chunks.end()) return;
    index = group.first + static_cast<uint64_t>(found - group.chunks.begin());
  }));
  if (!index.has_value()) return Damaged();
  return *index;
}

absl::StatusOr<std::string> ChunkTable::RecordOf(const Chunk &chunk) const {
  return TextAt(record_, chunk.record_offset, chunk.record_size);
}

std::unique_ptr<const Bytes> RebuiltChunks(
    std::unique_ptr<const ChunkTable> table,
    std::unique_ptr<ChunkRebuilder> rebuilder, SharedBlocks &kept) {
  return std::make_unique<ChunkedBytes>(std::move(table), std::move(rebuilder),
                                        kept);
}

}  // namespace refold
