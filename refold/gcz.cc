// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gcz.h"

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

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/gcz_table.h"
#include "zlib.h"

namespace refold {
namespace {

constexpr uint32_t kMagic = 0xB10BC001;
constexpr uint64_t kPointerBytes = 8;
constexpr uint64_t kChecksumBytes = 4;
// Zlib makes no less of anything: 1032 bytes of zeros are one byte.
constexpr uint64_t kMostUnpacked = 1100;

uint64_t NumberAt(std::span<const uint8_t> bytes, size_t at, size_t size) {
  uint64_t number = 0;
  for (size_t i = size; i > 0; --i) number = (number << 8) | bytes[at + i - 1];
  return number;
}

void AppendLittle(std::vector<uint8_t> &out, uint64_t number, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    out.push_back(static_cast<uint8_t>(number & 0xFF));
    number >>= 8;
  }
}

struct Header {
  uint64_t packed_bytes = 0;
  uint64_t image_bytes = 0;
  uint32_t block_bytes = 0;
  uint32_t blocks = 0;

  uint64_t data_at() const {
    return kGczHeaderBytes + (kPointerBytes + kChecksumBytes) * blocks;
  }
};

std::optional<Header> ParseHeader(std::span<const uint8_t> bytes) {
  if (!IsGcz(bytes)) return std::nullopt;
  Header header = {
      .packed_bytes = NumberAt(bytes, 8, 8),
      .image_bytes = NumberAt(bytes, 16, 8),
      .block_bytes = static_cast<uint32_t>(NumberAt(bytes, 24, 4)),
      .blocks = static_cast<uint32_t>(NumberAt(bytes, 28, 4)),
  };
  if (header.block_bytes == 0 || header.block_bytes > kMaxGczBlockBytes ||
      header.blocks == 0 || header.blocks > kMostGczBlocks ||
      header.image_bytes == 0 ||
      (header.image_bytes - 1) / header.block_bytes + 1 != header.blocks) {
    return std::nullopt;
  }
  return header;
}

struct Block {
  // After the tables.
  uint64_t begin = 0;
  uint32_t size = 0;
  uint32_t checksum = 0;
  GczBlockKind kind = GczBlockKind::kPacked;
};

struct Table {
  Header header;
  std::vector<Block> blocks;
};

absl::StatusOr<std::vector<uint8_t>> ReadPart(const Bytes &bytes,
                                              uint64_t offset, uint64_t size) {
  RETURN_IF_ERROR(CheckRange(bytes.size(), offset, size));
  std::vector<uint8_t> out(static_cast<size_t>(size));
  RETURN_IF_ERROR(bytes.ReadAt(offset, out));
  return out;
}

absl::StatusOr<Table> ReadTable(const Bytes &file) {
  std::vector<uint8_t> front(
      static_cast<size_t>(std::min<uint64_t>(file.size(), kGczHeaderBytes)));
  RETURN_IF_ERROR(file.ReadAt(0, front));
  std::optional<Header> header = ParseHeader(front);
  if (!header.has_value()) return absl::InvalidArgumentError("no GCZ");
  if (!InRange(file.size(), header->data_at(), header->packed_bytes)) {
    return absl::InvalidArgumentError("a GCZ that is cut short");
  }
  // So a small file cannot ask for the work of a huge one.
  if (header->image_bytes / kMostUnpacked > file.size()) {
    return absl::InvalidArgumentError("a GCZ that is too short for its image");
  }
  ASSIGN_OR_RETURN(
      std::vector<uint8_t> bytes,
      ReadPart(file, kGczHeaderBytes, header->data_at() - kGczHeaderBytes));
  Table table = {.header = *header, .blocks = {}};
  size_t checksums_at = size_t{kPointerBytes} * header->blocks;
  uint64_t begin = 0;
  for (size_t i = 0; i < header->blocks; ++i) {
    uint64_t next =
        i + 1 < header->blocks
            ? NumberAt(bytes, (i + 1) * kPointerBytes, kPointerBytes)
            : header->packed_bytes;
    std::optional<GczBlock> block = ReadGczBlock(
        NumberAt(bytes, i * kPointerBytes, kPointerBytes), next, begin);
    if (!block.has_value() || block->size > header->packed_bytes - begin) {
      return absl::InvalidArgumentError("a GCZ whose blocks are out of order");
    }
    table.blocks.push_back(
        {.begin = begin,
         .size = block->size,
         .checksum = static_cast<uint32_t>(NumberAt(
             bytes, checksums_at + i * kChecksumBytes, kChecksumBytes)),
         .kind = block->kind});
    begin += block->size;
  }
  return table;
}

// Packs as Dolphin does: zlib's own form, with its default memory and window.
// Stored recipes depend on every byte that zlib makes, so it stays the version
// that MODULE.bazel names, or this becomes a new version of the function.
class Packer {
 public:
  explicit Packer(int level) : level_(level) {}
  ~Packer() { deflateEnd(&stream_); }
  Packer(const Packer &) = delete;
  Packer &operator=(const Packer &) = delete;

  // `out` is what `in` is packed to.
  absl::Status Pack(std::span<uint8_t> in, std::vector<uint8_t> &out) {
    if (!is_ready_) {
      if (deflateInit(&stream_, level_) != Z_OK) {
        return absl::ResourceExhaustedError("No memory for zlib");
      }
      is_ready_ = true;
    }
    if (deflateReset(&stream_) != Z_OK) {
      return absl::InternalError("zlib cannot begin again");
    }
    out.resize(deflateBound(&stream_, in.size()));
    stream_.next_in = in.data();
    stream_.avail_in = static_cast<uInt>(in.size());
    stream_.next_out = out.data();
    stream_.avail_out = static_cast<uInt>(out.size());
    if (deflate(&stream_, Z_FINISH) != Z_STREAM_END) {
      return absl::InternalError("zlib does not finish");
    }
    out.resize(out.size() - stream_.avail_out);
    return absl::OkStatus();
  }

 private:
  int level_;
  bool is_ready_ = false;
  z_stream stream_{};
};

uint32_t ChecksumOf(std::span<const uint8_t> bytes) {
  return static_cast<uint32_t>(
      adler32(1, bytes.data(), static_cast<uInt>(bytes.size())));
}

// Fills `out` with the block `index` of the image, whose last block goes on
// with zeros.
absl::Status ReadImageBlock(const Bytes &image, uint64_t index,
                            std::span<uint8_t> out) {
  uint64_t begin = index * out.size();
  size_t count =
      static_cast<size_t>(std::min<uint64_t>(out.size(), image.size() - begin));
  RETURN_IF_ERROR(image.ReadAt(begin, out.first(count)));
  std::ranges::fill(out.subspan(count), uint8_t{0});
  return absl::OkStatus();
}

// Unpacks `packed` into all of `out`; false if it is anything else.
bool Unpack(std::span<uint8_t> packed, std::span<uint8_t> out) {
  // Not uncompress2, which zlib writes anew from time to time: these are what
  // third_party/zlib proves of each new version.
  z_stream stream{};
  if (inflateInit(&stream) != Z_OK) return false;
  absl::Cleanup end = [&stream] { inflateEnd(&stream); };
  stream.next_in = packed.data();
  stream.avail_in = static_cast<uInt>(packed.size());
  stream.next_out = out.data();
  stream.avail_out = static_cast<uInt>(out.size());
  return inflate(&stream, Z_FINISH) == Z_STREAM_END && stream.avail_in == 0 &&
         stream.avail_out == 0;
}

// Fills `out` with what the file has as that block; false if it does not
// unpack.
absl::StatusOr<bool> ReadFileBlock(const Bytes &file, const Table &table,
                                   size_t index, std::span<uint8_t> out) {
  const Block &block = table.blocks[index];
  ASSIGN_OR_RETURN(
      std::vector<uint8_t> packed,
      ReadPart(file, table.header.data_at() + block.begin, block.size));
  if (!HasStoredBit(block.kind)) return Unpack(packed, out);
  if (packed.size() != out.size()) return false;
  absl::c_copy(packed, out.begin());
  return true;
}

// Bytes in blocks of which one is made at a time. The last one is kept, as a
// reader comes back for the rest of it.
class BlockCache {
 public:
  template <typename Make>
  absl::StatusOr<std::span<const uint8_t>> Get(size_t index, Make make) {
    if (index_ != index) {
      index_.reset();
      RETURN_IF_ERROR(make(bytes_));
      index_ = index;
    }
    return bytes_;
  }

 private:
  std::optional<size_t> index_;
  std::vector<uint8_t> bytes_;
};

class GczImage : public Bytes {
 public:
  GczImage(const Bytes &file, Table table)
      : file_(file), table_(std::move(table)) {}

  uint64_t size() const override { return table_.header.image_bytes; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    absl::MutexLock lock(mutex_);
    while (!out.empty()) {
      size_t index = static_cast<size_t>(offset / table_.header.block_bytes);
      size_t from = static_cast<size_t>(offset % table_.header.block_bytes);
      ASSIGN_OR_RETURN(
          std::span<const uint8_t> block,
          cache_.Get(index, [&](std::vector<uint8_t> &bytes) -> absl::Status {
            bytes.resize(table_.header.block_bytes);
            ASSIGN_OR_RETURN(bool is_good,
                             ReadFileBlock(file_, table_, index, bytes));
            if (!is_good) std::ranges::fill(bytes, uint8_t{0});
            return absl::OkStatus();
          }));
      size_t count = std::min(out.size(), block.size() - from);
      absl::c_copy(block.subspan(from, count), out.begin());
      out = out.subspan(count);
      offset += count;
    }
    return absl::OkStatus();
  }

 private:
  const Bytes &file_;
  Table table_;
  mutable absl::Mutex mutex_;
  mutable BlockCache cache_ ABSL_GUARDED_BY(mutex_);
};

// The record: the header of the file, the level in one byte, for each block its
// size and kind in one number of 4 bytes, then the checksum of each. Then a
// hash of all that.
std::string EncodeRecord(std::span<const uint8_t> header, int level,
                         std::span<const Block> blocks) {
  std::vector<uint8_t> bytes(header.begin(), header.end());
  bytes.push_back(static_cast<uint8_t>(level));
  for (const Block &block : blocks) {
    AppendLittle(bytes, CodeGczBlock({.size = block.size, .kind = block.kind}),
                 4);
  }
  for (const Block &block : blocks) AppendLittle(bytes, block.checksum, 4);
  std::string record(bytes.begin(), bytes.end());
  AppendHash(record);
  return record;
}

absl::Status DamagedRecord() {
  return absl::DataLossError("a damaged record of a GCZ");
}

// The file, made again.
class GczFile : public Bytes {
 public:
  static absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      const Bytes &image, const Bytes &record,
      const Bytes *absl_nullable rest) {
    constexpr uint64_t kMaxRecordBytes = uint64_t{9} * kMostGczBlocks;
    if (record.size() > kMaxRecordBytes) return DamagedRecord();
    ASSIGN_OR_RETURN(std::vector<uint8_t> all,
                     ReadPart(record, 0, record.size()));
    std::string text(all.begin(), all.end());
    std::string_view whole = text;
    if (!TakeHash(whole)) return DamagedRecord();
    std::span<const uint8_t> bytes =
        std::span<const uint8_t>(all).first(whole.size());
    if (bytes.size() < kGczHeaderBytes + 1) return DamagedRecord();
    std::optional<Header> header = ParseHeader(bytes.first(kGczHeaderBytes));
    if (!header.has_value() || header->image_bytes != image.size()) {
      return DamagedRecord();
    }
    int level = bytes[kGczHeaderBytes];
    size_t sizes_at = kGczHeaderBytes + 1;
    if (level < Z_BEST_SPEED || level > Z_BEST_COMPRESSION ||
        bytes.size() != sizes_at + size_t{8} * header->blocks) {
      return DamagedRecord();
    }

    std::unique_ptr<GczFile> file(new GczFile(image, rest, *header, level));
    file->front_.assign(bytes.begin(), bytes.begin() + kGczHeaderBytes);
    uint64_t rest_end = 0;
    uint64_t begin = 0;
    for (size_t i = 0; i < header->blocks; ++i) {
      std::optional<GczBlock> read = DecodeGczBlock(
          static_cast<uint32_t>(NumberAt(bytes, sizes_at + i * 4, 4)));
      if (!read.has_value()) return DamagedRecord();
      Block block = {
          .begin = begin,
          .size = read->size,
          .checksum = static_cast<uint32_t>(
              NumberAt(bytes, sizes_at + (size_t{header->blocks} + i) * 4, 4)),
          .kind = read->kind};
      AppendLittle(file->front_, MakeGczPointer(begin, block.kind),
                   kPointerBytes);
      file->rest_at_.push_back(rest_end);
      if (block.kind == GczBlockKind::kOther ||
          block.kind == GczBlockKind::kOtherStored) {
        rest_end += block.size;
      }
      begin += block.size;
      file->ends_.push_back(header->data_at() + begin);
      file->blocks_.push_back(block);
    }
    for (const Block &block : file->blocks_) {
      AppendLittle(file->front_, block.checksum, kChecksumBytes);
    }
    uint64_t rest_size = file->rest_ == nullptr ? 0 : file->rest_->size();
    if (rest_size < rest_end || begin != header->packed_bytes) {
      return DamagedRecord();
    }
    file->tail_at_ = rest_end;
    std::optional<uint64_t> end =
        EndOfPart(header->data_at() + begin, rest_size - rest_end);
    if (!end.has_value()) return DamagedRecord();
    file->size_ = *end;
    return file;
  }

  uint64_t size() const override { return size_; }

  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, 0));
    // The header and the tables, the blocks, and what is after them.
    auto end_of = [&](size_t part) {
      if (part == 0) return uint64_t{front_.size()};
      return part <= ends_.size() ? ends_[part - 1] : size_;
    };
    size_t part =
        offset < front_.size() ? 0 : FindPart(ends_, offset) + size_t{1};
    if (offset == size_) return std::vector<uint64_t>();
    std::vector<uint64_t> places = {part == 0 ? 0 : end_of(part - 1)};
    for (; places.size() <= most && places.back() < size_; ++part) {
      if (end_of(part) != places.back()) places.push_back(end_of(part));
    }
    return places;
  }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    if (offset < front_.size() && !out.empty()) {
      size_t from = static_cast<size_t>(offset);
      size_t count = std::min(out.size(), front_.size() - from);
      absl::c_copy(std::span(front_).subspan(from, count), out.begin());
      out = out.subspan(count);
      offset += count;
    }
    if (out.empty()) return absl::OkStatus();
    absl::MutexLock lock(mutex_);
    for (size_t index = FindPart(ends_, offset);
         !out.empty() && index < blocks_.size(); ++index) {
      const Block &block = blocks_[index];
      size_t from =
          static_cast<size_t>(offset - (header_.data_at() + block.begin));
      ASSIGN_OR_RETURN(std::span<const uint8_t> packed,
                       cache_.Get(index, [&](std::vector<uint8_t> &bytes) {
                         mutex_.AssertHeld();
                         return MakeBlock(index, bytes);
                       }));
      size_t count = std::min(out.size(), packed.size() - from);
      absl::c_copy(packed.subspan(from, count), out.begin());
      out = out.subspan(count);
      offset += count;
    }
    if (out.empty()) return absl::OkStatus();
    // What is after the last block.
    return rest_->ReadAt(tail_at_ + (offset - ends_.back()), out);
  }

 private:
  GczFile(const Bytes &image, const Bytes *absl_nullable rest, Header header,
          int level)
      : image_(image), rest_(rest), header_(header), packer_(level) {}

  absl::Status MakeBlock(size_t index, std::vector<uint8_t> &out) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_) {
    const Block &block = blocks_[index];
    switch (block.kind) {
      case GczBlockKind::kPacked:
        room_.resize(header_.block_bytes);
        RETURN_IF_ERROR(ReadImageBlock(image_, index, room_));
        RETURN_IF_ERROR(packer_.Pack(room_, out));
        break;
      case GczBlockKind::kStored:
        out.resize(header_.block_bytes);
        RETURN_IF_ERROR(ReadImageBlock(image_, index, out));
        break;
      case GczBlockKind::kOther:
      case GczBlockKind::kOtherStored:
        out.resize(block.size);
        return rest_->ReadAt(rest_at_[index], out);
    }
    if (out.size() != block.size || ChecksumOf(out) != block.checksum) {
      return absl::DataLossError("a block of a GCZ is not made as it was");
    }
    return absl::OkStatus();
  }

  const Bytes &image_;
  const Bytes *absl_nullable rest_;
  Header header_;
  // The header and the tables.
  std::vector<uint8_t> front_;
  std::vector<Block> blocks_;
  // Of each block, where it ends in the file, and where in the rest it would
  // be.
  std::vector<uint64_t> ends_;
  std::vector<uint64_t> rest_at_;
  uint64_t tail_at_ = 0;
  uint64_t size_ = 0;

  mutable absl::Mutex mutex_;
  mutable BlockCache cache_ ABSL_GUARDED_BY(mutex_);
  mutable Packer packer_ ABSL_GUARDED_BY(mutex_);
  mutable std::vector<uint8_t> room_ ABSL_GUARDED_BY(mutex_);
};

class GczOpener : public Function {
 public:
  std::string_view name() const override { return "gcz"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (!parameters.empty() || inputs.size() < 2 || inputs.size() > 3) {
      return absl::DataLossError("a damaged recipe for a GCZ");
    }
    return GczFile::Open(*inputs[0], *inputs[1],
                         inputs.size() == 3 ? inputs[2] : nullptr);
  }
  bool keeps_work() const override { return true; }
};

// The level that makes most of the first blocks that say something: many levels
// make the same of a block that is simple.
absl::StatusOr<int> FindLevel(const Bytes &file, const Table &table) {
  constexpr size_t kTold = 32;
  // One that is all zeros is packed to less.
  constexpr uint32_t kLeastPacked = 256;
  std::vector<std::vector<uint8_t>> packed;
  std::vector<std::vector<uint8_t>> contents;
  for (size_t i = 0; i < table.blocks.size() && packed.size() < kTold; ++i) {
    const Block &block = table.blocks[i];
    if (HasStoredBit(block.kind) || block.size < kLeastPacked) continue;
    std::vector<uint8_t> content(table.header.block_bytes);
    ASSIGN_OR_RETURN(bool is_good, ReadFileBlock(file, table, i, content));
    if (!is_good) continue;
    ASSIGN_OR_RETURN(
        packed.emplace_back(),
        ReadPart(file, table.header.data_at() + block.begin, block.size));
    contents.push_back(std::move(content));
  }
  int best = Z_BEST_COMPRESSION;
  size_t most = 0;
  for (int level = Z_BEST_COMPRESSION; level >= Z_BEST_SPEED; --level) {
    Packer packer(level);
    size_t right = 0;
    std::vector<uint8_t> made;
    for (size_t i = 0; i < packed.size(); ++i) {
      RETURN_IF_ERROR(packer.Pack(contents[i], made));
      if (made == packed[i]) ++right;
    }
    if (right > most) {
      most = right;
      best = level;
    }
    if (right == packed.size()) break;
  }
  return best;
}

}  // namespace

bool IsGcz(std::span<const uint8_t> front) {
  return front.size() >= kGczHeaderBytes && NumberAt(front, 0, 4) == kMagic;
}

absl::StatusOr<std::unique_ptr<const Bytes>> OpenGczImage(const Bytes &file) {
  ASSIGN_OR_RETURN(Table table, ReadTable(file));
  return std::make_unique<GczImage>(file, std::move(table));
}

absl::StatusOr<SplitGczFile> SplitGcz(const Bytes &file, const Bytes &image) {
  ASSIGN_OR_RETURN(Table table, ReadTable(file));
  if (image.size() != table.header.image_bytes) {
    return absl::InvalidArgumentError("not the image of this GCZ");
  }
  ASSIGN_OR_RETURN(int level, FindLevel(file, table));

  SplitGczFile split = {.record = "",
                        .rest = nullptr,
                        .blocks = table.blocks.size(),
                        .rest_blocks = 0};
  std::vector<std::unique_ptr<const Bytes>> rest;
  Packer packer(level);
  std::vector<uint8_t> content(table.header.block_bytes);
  std::vector<uint8_t> made;
  for (size_t i = 0; i < table.blocks.size(); ++i) {
    Block &block = table.blocks[i];
    uint64_t begin = table.header.data_at() + block.begin;
    ASSIGN_OR_RETURN(std::vector<uint8_t> packed,
                     ReadPart(file, begin, block.size));
    RETURN_IF_ERROR(ReadImageBlock(image, i, content));
    bool is_stored = HasStoredBit(block.kind);
    if (!is_stored) RETURN_IF_ERROR(packer.Pack(content, made));
    if (packed == (is_stored ? content : made) &&
        ChecksumOf(packed) == block.checksum) {
      continue;
    }
    block.kind = InRest(block.kind);
    ++split.rest_blocks;
    ASSIGN_OR_RETURN(rest.emplace_back(), Slice(file, begin, block.size));
  }
  uint64_t end = table.header.data_at() + table.header.packed_bytes;
  if (end < file.size()) {
    ASSIGN_OR_RETURN(rest.emplace_back(), Slice(file, end, file.size() - end));
  }
  if (!rest.empty()) {
    ASSIGN_OR_RETURN(split.rest, Join(std::move(rest)));
  }
  ASSIGN_OR_RETURN(std::vector<uint8_t> header,
                   ReadPart(file, 0, kGczHeaderBytes));
  split.record = EncodeRecord(header, level, table.blocks);
  return split;
}

std::unique_ptr<const Function> GczFunction() {
  return std::make_unique<GczOpener>();
}

}  // namespace refold
