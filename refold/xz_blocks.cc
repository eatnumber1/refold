// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/xz_blocks.h"

#include <lzma.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

using ByteVector = std::vector<uint8_t>;
using Filters = std::array<lzma_filter, LZMA_FILTERS_MAX + 1>;
using HeaderBytes = std::array<uint8_t, LZMA_STREAM_HEADER_SIZE>;

constexpr lzma_check kCheck = LZMA_CHECK_CRC64;
// Of an index: a block takes less than 100 bytes of it.
constexpr uint64_t kMostIndexMemory = uint64_t{1} << 28;
// The dictionary, and what the decoder has beside it.
constexpr uint64_t kMostDecoderMemory = kXzBlockBytes + (uint64_t{1} << 20);

absl::Status Damaged() { return absl::DataLossError("A damaged .xz file"); }

absl::Status StatusOf(lzma_ret result) {
  if (result == LZMA_OK || result == LZMA_STREAM_END) return absl::OkStatus();
  if (result == LZMA_MEM_ERROR) {
    return absl::ResourceExhaustedError("No memory for liblzma");
  }
  if (result == LZMA_PROG_ERROR) {
    return absl::InternalError("liblzma was used in a wrong way");
  }
  return Damaged();
}

class Output {
 public:
  explicit Output(const bedrock::FileDescriptor &file) : file_(file) {}

  absl::Status Write(std::span<const uint8_t> data) {
    while (!data.empty()) {
      ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                         file_, data.data(), data.size(),
                                         static_cast<off_t>(size_)));
      size_ += count;
      data = data.subspan(count);
    }
    return absl::OkStatus();
  }
  uint64_t size() const { return size_; }

 private:
  const bedrock::FileDescriptor &file_;
  uint64_t size_ = 0;
};

struct PackedBlock {
  ByteVector bytes;
  lzma_vli unpadded_size = 0;
};

absl::StatusOr<PackedBlock> PackBlock(std::span<const uint8_t> data,
                                      Filters filters) {
  lzma_block block{};
  block.version = 0;
  block.check = kCheck;
  block.filters = filters.data();
  PackedBlock packed;
  packed.bytes.resize(lzma_block_buffer_bound(data.size()));
  size_t size = 0;
  RETURN_IF_ERROR(StatusOf(lzma_block_buffer_encode(
      &block, nullptr, data.data(), data.size(), packed.bytes.data(), &size,
      packed.bytes.size())));
  packed.bytes.resize(size);
  packed.unpadded_size = lzma_block_unpadded_size(&block);
  return packed;
}

// A block up to so long is packed in each way: what is best for a part of it
// says too little.
constexpr size_t kMostTriedBytes = size_t{1} << 17;
// The sample of a longer one up to this is a quarter of it.
constexpr size_t kMostShortBytes = size_t{1} << 20;

// Of a block that is not longer: a quarter of each eighth, at another place in
// each. The ends of a program are not like its code.
ByteVector QuarterOf(std::span<const uint8_t> data) {
  // Of 4, 8, 16 and 32 pieces, 8 chose best for 250 blocks (2026-12-28).
  constexpr size_t kPieces = 8;
  // Frames of 8 bytes stay where they are in their 8.
  constexpr size_t kFrame = 8;
  // Half of the block in three ways, and then all of it in one, would take five
  // sixths of the time of all of it in three.
  constexpr size_t kShare = 4;
  // This goes through all eight places.
  constexpr size_t kNextPlace = 5;
  size_t stretch = data.size() / kPieces / kFrame * kFrame;
  size_t length = stretch / kShare / kFrame * kFrame;
  ByteVector sample;
  sample.reserve(kPieces * length);
  for (size_t i = 0; i < kPieces; ++i) {
    size_t place =
        (stretch - length) * ((i * kNextPlace) % kPieces) / (kPieces - 1);
    size_t at = (i * stretch) + (place / kFrame * kFrame);
    std::ranges::copy(data.subspan(at, length), std::back_inserter(sample));
  }
  return sample;
}

// A sixteenth of a longer block: a piece of each stretch, at another place in
// each, as data often comes in units of a round size.
ByteVector SampleOf(std::span<const uint8_t> data) {
  constexpr size_t kPieceBytes = size_t{1} << 14;
  constexpr size_t kPieces = 16;
  ByteVector sample;
  sample.reserve(data.size() / kPieces + kPieceBytes);
  // Frames of 8 bytes stay where they are in their 8.
  for (size_t i = 0; i * kPieces * kPieceBytes < data.size(); ++i) {
    // Five goes through all sixteen places.
    size_t at = (i * kPieces + i * 5 % kPieces) * kPieceBytes;
    if (at >= data.size()) break;
    std::span<const uint8_t> piece = data.subspan(at);
    std::ranges::copy(piece.first(std::min(kPieceBytes, piece.size())),
                      std::back_inserter(sample));
  }
  return sample;
}

absl::StatusOr<std::vector<PackedBlock>> PackEach(
    std::span<const uint8_t> data, std::span<const Filters> ways) {
  absl::FixedArray<absl::StatusOr<PackedBlock>> tried(ways.size());
  {
    // Each takes long, so they run at the same time.
    std::vector<std::jthread> threads;
    for (size_t i = 0; i < ways.size(); ++i) {
      threads.emplace_back([&, i] { tried[i] = PackBlock(data, ways[i]); });
    }
  }
  std::vector<PackedBlock> packed;
  for (absl::StatusOr<PackedBlock> &one : tried) {
    ASSIGN_OR_RETURN(packed.emplace_back(), std::move(one));
  }
  return packed;
}

// The smallest that any of the ways makes, or for a longer block those that a
// sample does not rule out.
absl::StatusOr<PackedBlock> PackBest(std::span<const uint8_t> data) {
  lzma_options_lzma strongest;
  if (lzma_lzma_preset(&strongest, 9 | LZMA_PRESET_EXTREME)) {
    return absl::InternalError("liblzma does not know its strongest preset");
  }
  constexpr uint32_t kLeastDictionary = 4096;
  strongest.dict_size =
      std::max(static_cast<uint32_t>(data.size()), kLeastDictionary);
  // For numbers and frames of 2, 4 or 8 bytes, as most of what is on the disc
  // of a game: what a byte is like hangs on where in its 8 it is.
  lzma_options_lzma aligned = strongest;
  aligned.lc = 1;
  aligned.lp = 3;
  aligned.pb = 3;
  constexpr lzma_filter kEnd = {.id = LZMA_VLI_UNKNOWN, .options = nullptr};
  lzma_filter lzma2 = {.id = LZMA_FILTER_LZMA2, .options = &strongest};

  const std::array<Filters, 3> ways = {{
      {lzma2, kEnd},
      // For the machine code of x86.
      {lzma_filter{.id = LZMA_FILTER_X86, .options = nullptr}, lzma2, kEnd},
      {lzma_filter{.id = LZMA_FILTER_LZMA2, .options = &aligned}, kEnd},
  }};
  std::vector<Filters> left(ways.begin(), ways.end());
  if (data.size() > kMostTriedBytes) {
    bool is_short = data.size() <= kMostShortBytes;
    ASSIGN_OR_RETURN(
        std::vector<PackedBlock> samples,
        PackEach(is_short ? QuarterOf(data) : SampleOf(data), ways));
    auto size_of = [&](size_t way) { return samples[way].bytes.size(); };
    size_t best = size_of(1) < size_of(0) ? 1 : 0;
    size_t other = 2;
    if (size_of(other) < size_of(best)) std::swap(best, other);
    left = {ways.at(best)};
    // Calls in machine code go to the same places from far apart, which a
    // sample shows too little of. So where the filter for it is of use, it has
    // to be clearly better or worse than the third way, or both are tried.
    bool is_code = size_of(1) < size_of(0) / 100 * 99;
    if (is_code && size_of(other) < size_of(best) / 100 * 105) {
      left.push_back(ways.at(other));
    }
  }
  ASSIGN_OR_RETURN(std::vector<PackedBlock> packed, PackEach(data, left));
  return std::move(*std::ranges::min_element(
      packed, {}, [](const PackedBlock &one) { return one.bytes.size(); }));
}

struct IndexDeleter {
  void operator()(lzma_index *index) const { lzma_index_end(index, nullptr); }
};
using Index = std::unique_ptr<lzma_index, IndexDeleter>;

class XzBytes : public Bytes {
 public:
  XzBytes(const Bytes &file, Index index, SharedBlocks &blocks)
      : file_(file),
        index_(std::move(index)),
        size_(lzma_index_uncompressed_size(index_.get())),
        blocks_(blocks),
        owner_(blocks_.NewOwner()) {}
  ~XzBytes() override { blocks_.Drop(owner_); }

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    // As Join reads its parts, which is proven (refold/core/proof).
    JoinedRead read = {.offset = offset, .left = out.size()};
    while (read.left != 0) {
      lzma_index_iter place;
      lzma_index_iter_init(&place, index_.get());
      if (lzma_index_iter_locate(&place, read.offset)) return Damaged();
      uint64_t begin = place.block.uncompressed_file_offset;
      JoinedRead::Turn turn =
          read.Step(begin, begin + place.block.uncompressed_size);
      std::span<uint8_t> part = out.first(turn.count);
      uint64_t number = place.block.number_in_file;
      if (!blocks_.Read(owner_, number, turn.from, part)) {
        // Two readers may both decode it.
        ASSIGN_OR_RETURN(ByteVector block, Decode(place));
        std::ranges::copy(
            std::span<const uint8_t>(block).subspan(turn.from, part.size()),
            part.begin());
        blocks_.Keep(owner_, number, std::move(block));
      }
      out = out.subspan(turn.count);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, 1));
    lzma_index_iter place;
    lzma_index_iter_init(&place, index_.get());
    if (lzma_index_iter_locate(&place, offset)) return Damaged();
    std::vector<uint64_t> parts = {place.block.uncompressed_file_offset};
    do {
      parts.push_back(parts.back() + place.block.uncompressed_size);
    } while (parts.size() <= most &&
             !lzma_index_iter_next(&place, LZMA_INDEX_ITER_NONEMPTY_BLOCK));
    return parts;
  }

 private:
  absl::StatusOr<ByteVector> Decode(const lzma_index_iter &place) const {
    if (place.block.uncompressed_size > kXzBlockBytes ||
        place.block.total_size > lzma_block_buffer_bound(kXzBlockBytes)) {
      return Damaged();
    }
    ByteVector packed(place.block.total_size);
    RETURN_IF_ERROR(file_.ReadAt(place.block.compressed_file_offset, packed));

    Filters filters;
    lzma_block block{};
    block.version = 0;
    block.check = place.stream.flags->check;
    block.filters = filters.data();
    if (packed.empty() || packed[0] == 0) return Damaged();
    block.header_size = lzma_block_header_size_decode(packed[0]);
    if (block.header_size > packed.size()) return Damaged();
    RETURN_IF_ERROR(
        StatusOf(lzma_block_header_decode(&block, nullptr, packed.data())));
    absl::Cleanup free_options = [&] {
      lzma_filters_free(filters.data(), nullptr);
    };
    RETURN_IF_ERROR(StatusOf(
        lzma_block_compressed_size(&block, place.block.unpadded_size)));
    if (lzma_raw_decoder_memusage(filters.data()) > kMostDecoderMemory) {
      return Damaged();
    }
    ByteVector unpacked(place.block.uncompressed_size);
    size_t read = block.header_size;
    size_t written = 0;
    RETURN_IF_ERROR(StatusOf(lzma_block_buffer_decode(
        &block, nullptr, packed.data(), &read, packed.size(), unpacked.data(),
        &written, unpacked.size())));
    if (written != unpacked.size() || read != packed.size()) return Damaged();
    return unpacked;
  }

  const Bytes &file_;
  Index index_;
  uint64_t size_;
  SharedBlocks &blocks_;
  uint64_t owner_;
};

// The index of a file that has one stream and nothing else.
absl::StatusOr<Index> ReadIndex(const Bytes &file) {
  HeaderBytes header;
  HeaderBytes footer;
  if (file.size() < header.size() + footer.size()) return Damaged();
  RETURN_IF_ERROR(file.ReadAt(0, header));
  uint64_t index_end = file.size() - footer.size();
  RETURN_IF_ERROR(file.ReadAt(index_end, footer));
  lzma_stream_flags at_begin;
  lzma_stream_flags at_end;
  RETURN_IF_ERROR(
      StatusOf(lzma_stream_header_decode(&at_begin, header.data())));
  RETURN_IF_ERROR(StatusOf(lzma_stream_footer_decode(&at_end, footer.data())));
  RETURN_IF_ERROR(StatusOf(lzma_stream_flags_compare(&at_begin, &at_end)));
  if (at_end.backward_size > index_end - header.size() ||
      at_end.backward_size > kMostIndexMemory) {
    return Damaged();
  }
  ByteVector bytes(at_end.backward_size);
  RETURN_IF_ERROR(file.ReadAt(index_end - bytes.size(), bytes));
  lzma_index *decoded = nullptr;
  uint64_t memory = kMostIndexMemory;
  size_t read = 0;
  RETURN_IF_ERROR(StatusOf(lzma_index_buffer_decode(
      &decoded, &memory, nullptr, bytes.data(), &read, bytes.size())));
  Index index(decoded);
  RETURN_IF_ERROR(StatusOf(lzma_index_stream_flags(decoded, &at_end)));
  if (lzma_index_file_size(decoded) != file.size() ||
      lzma_index_block_count(decoded) > kMostXzBlocks) {
    return Damaged();
  }
  return index;
}

class Unxz : public Function {
 public:
  std::string_view name() const override { return "unxz"; }
  uint32_t version() const override { return 1; }
  // The blocks that were decoded last.
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) {
      return absl::DataLossError("a damaged recipe for an .xz file");
    }
    ASSIGN_OR_RETURN(Index index, ReadIndex(*inputs[0]));
    return std::make_unique<XzBytes>(*inputs[0], std::move(index), blocks_);
  }

 private:
  // A read through a container and its headers, inside another, needs four.
  mutable SharedBlocks blocks_{4 * kXzBlockBytes};
};

}  // namespace

absl::StatusOr<uint64_t> WriteXzBlocks(const Bytes &bytes,
                                       std::span<const uint64_t> groups,
                                       const bedrock::FileDescriptor &out) {
  Output output(out);
  lzma_stream_flags flags{};
  flags.version = 0;
  flags.check = kCheck;
  HeaderBytes header;
  RETURN_IF_ERROR(StatusOf(lzma_stream_header_encode(&flags, header.data())));
  RETURN_IF_ERROR(output.Write(header));

  Index index(lzma_index_init(nullptr));
  if (index == nullptr) return StatusOf(LZMA_MEM_ERROR);
  ByteVector block;
  uint64_t offset = 0;
  for (uint64_t group : groups) {
    for (; group != 0; group -= block.size(), offset += block.size()) {
      block.resize(std::min(kXzBlockBytes, group));
      RETURN_IF_ERROR(bytes.ReadAt(offset, block));
      ASSIGN_OR_RETURN(PackedBlock packed, PackBest(block));
      RETURN_IF_ERROR(StatusOf(lzma_index_append(
          index.get(), nullptr, packed.unpadded_size, block.size())));
      RETURN_IF_ERROR(output.Write(packed.bytes));
    }
  }
  if (offset != bytes.size()) {
    return absl::InvalidArgumentError("The groups are not all of the bytes");
  }

  ByteVector index_bytes(lzma_index_size(index.get()));
  size_t size = 0;
  RETURN_IF_ERROR(StatusOf(lzma_index_buffer_encode(
      index.get(), index_bytes.data(), &size, index_bytes.size())));
  RETURN_IF_ERROR(output.Write(index_bytes));
  flags.backward_size = index_bytes.size();
  HeaderBytes footer;
  RETURN_IF_ERROR(StatusOf(lzma_stream_footer_encode(&flags, footer.data())));
  RETURN_IF_ERROR(output.Write(footer));
  return output.size();
}

std::unique_ptr<const Function> UnxzFunction() {
  return std::make_unique<Unxz>();
}

}  // namespace refold
