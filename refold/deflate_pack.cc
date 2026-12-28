// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/deflate_run.h"
#include "refold/hash.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

// Streams are put into one chunk up to so many bytes, of contents or packed.
constexpr size_t kChunkBytes = size_t{1} << 18;

// So much of what was made is kept.
constexpr size_t kMostKept = size_t{1} << 25;

// The first version whose records say how much is searched.
constexpr uint32_t kVersionWithSearched = 3;

// A chunk's record is this many bytes of a hash, then how much is searched for
// matches (DeflateRun), from which refold/read_time.h calculates how long it
// takes, then the size of the window, and then of each run how much it unpacks
// to and its record. The hash is of all that follows it and of the contents
// with the window: preflate gets no bytes that were damaged.
constexpr size_t kCheckBytes = 8;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of Deflate streams");
}

std::string CheckOf(std::string_view runs, std::span<const uint8_t> contents) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(runs));
  hash.Update(contents);
  auto digest = hash.Digest();
  auto check = std::span(digest).first<kCheckBytes>();
  return std::string(check.begin(), check.end());
}

absl::StatusOr<std::vector<uint8_t>> RebuildChunk(const Bytes &contents,
                                                  const Chunk &chunk,
                                                  std::string_view record,
                                                  bool has_searched) {
  if (record.size() < kCheckBytes) return Damaged();
  std::string_view check = record.substr(0, kCheckBytes);
  record.remove_prefix(kCheckBytes);
  Decoder decoder = {.left = record};
  if (has_searched) decoder.ShortNumber();
  uint64_t window = decoder.ShortNumber();
  if (!decoder.ok ||
      window > std::min<uint64_t>(kDeflateWindow, chunk.contents_offset)) {
    return Damaged();
  }
  std::vector<uint8_t> unpacked(window + chunk.contents_size);
  RETURN_IF_ERROR(contents.ReadAt(chunk.contents_offset - window, unpacked));
  if (CheckOf(record, unpacked) != check) return Damaged();

  std::vector<uint8_t> packed;
  std::span<const uint8_t> left = unpacked;
  while (!decoder.left.empty()) {
    uint64_t size = decoder.ShortNumber();
    std::string_view run = decoder.Bytes(decoder.ShortNumber());
    if (!decoder.ok || size > left.size() - window) return Damaged();
    ASSIGN_OR_RETURN(std::vector<uint8_t> made,
                     RebuildRun(left.first(window + size), window, run));
    packed.insert(packed.end(), made.begin(), made.end());
    left = left.subspan(window + size);
    // The others begin their streams.
    window = 0;
  }
  if (!decoder.ok) return Damaged();
  return packed;
}

class DeflateRebuilder : public ChunkRebuilder {
 public:
  DeflateRebuilder(const ChunkTable &table, bool has_searched)
      : table_(table), has_searched_(has_searched) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    return RebuildChunk(table_.contents(), chunk, record, has_searched_);
  }

 private:
  const ChunkTable &table_;
  bool has_searched_;
};

class DeflatePacker : public Function {
 public:
  explicit DeflatePacker(uint32_t version) : version_(version) {}

  std::string_view name() const override { return "deflate-pack"; }
  uint32_t version() const override { return version_; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    if (!table->file_record().empty()) return Damaged();
    auto rebuilder = std::make_unique<DeflateRebuilder>(
        *table, version_ >= kVersionWithSearched);
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  uint32_t version_;
  mutable SharedBlocks kept_{kMostKept};
};

}  // namespace

absl::Status DeflatePackWriter::Add(const Bytes &packed,
                                    std::span<const DeflateRun> runs,
                                    const Bytes &contents, uint64_t offset) {
  uint64_t begin = offset;
  uint64_t packed_offset = 0;
  for (const DeflateRun &run : runs) {
    size_t window = std::min<uint64_t>(offset - begin, kDeflateWindow);
    if (window != 0 || offset != offset_ + contents_.size() - window_ ||
        contents_.size() + run.unpacked_size > 2 * kChunkBytes ||
        packed_.size() + run.packed_size > 2 * kChunkBytes) {
      RETURN_IF_ERROR(EndChunk());
    }
    if (runs_.empty()) {
      offset_ = offset;
      window_ = window;
      contents_.resize(window);
      RETURN_IF_ERROR(contents.ReadAt(offset - window, contents_));
      AppendShortNumber(runs_, window);
    }
    size_t had = contents_.size();
    contents_.resize(had + run.unpacked_size);
    RETURN_IF_ERROR(contents.ReadAt(offset, std::span(contents_).subspan(had)));
    had = packed_.size();
    packed_.resize(had + run.packed_size);
    RETURN_IF_ERROR(
        packed.ReadAt(packed_offset, std::span(packed_).subspan(had)));
    AppendShortNumber(runs_, run.unpacked_size);
    AppendShortNumber(runs_, run.record.size());
    runs_ += run.record;
    searched_ += run.searched;
    offset += run.unpacked_size;
    packed_offset += run.packed_size;
    if (contents_.size() - window_ >= kChunkBytes ||
        packed_.size() >= kChunkBytes) {
      RETURN_IF_ERROR(EndChunk());
    }
  }
  return absl::OkStatus();
}

absl::Status DeflatePackWriter::EndChunk() {
  if (!packed_.empty()) {
    std::string record;
    AppendShortNumber(record, searched_);
    record += runs_;
    RETURN_IF_ERROR(
        table_.Add(offset_, contents_.size() - window_, packed_,
                   absl::StrCat(CheckOf(record, contents_), record)));
  }
  contents_.clear();
  packed_.clear();
  runs_.clear();
  searched_ = 0;
  window_ = 0;
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> DeflatePackWriter::Finish() {
  RETURN_IF_ERROR(EndChunk());
  return table_.Finish("");
}

absl_nonnull std::unique_ptr<const Function> DeflatePackFunction() {
  return std::make_unique<DeflatePacker>(kVersionWithSearched);
}
absl_nonnull std::unique_ptr<const Function> DeflatePackFunction2() {
  return std::make_unique<DeflatePacker>(2);
}

}  // namespace refold
