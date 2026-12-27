// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/subchannel_codec.h"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "lzma_sdk/7zTypes.h"
#include "lzma_sdk/LzmaDec.h"
#include "lzma_sdk/LzmaEnc.h"
#include "refold/byte_source.h"
#include "refold/sdk.h"
#include "refold/subchannel_predictor.h"

namespace refold {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr std::array<uint8_t, 7> kMagic = {'R', 'F', 'S', 'U', 'B', 'C', 'H'};
constexpr uint8_t kVersion = 1;
constexpr size_t kHeaderBytes = 16;
constexpr size_t kSizeBytes = 4;
constexpr size_t kCrcBytes = 4;
constexpr uint64_t kBlockSectors = 16'384;
constexpr uint64_t kBlockBytes = kBlockSectors * kSubchannelBytes;
// More than 2^32 sectors, so that no sum of lengths can wrap.
constexpr uint64_t kMaxBytes = uint64_t{1} << 40;

// LZMA's settings, and a dictionary that is longer than what a block has.
constexpr int kLiteralContextBits = 3;
constexpr int kLiteralPositionBits = 0;
constexpr int kPositionBits = 0;
constexpr uint32_t kDictionaryBytes = 1 << 21;

void AppendNumber(Bytes &out, uint64_t number, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i) {
    out.push_back(static_cast<uint8_t>(number >> (8 * i)));
  }
}

uint64_t NumberOf(std::span<const uint8_t> bytes) {
  uint64_t number = 0;
  for (size_t i = bytes.size(); i > 0; --i) number = number << 8 | bytes[i - 1];
  return number;
}

uint32_t CrcOf(std::span<const uint8_t> bytes) {
  Crc32 crc;
  crc.Update(bytes);
  return crc.value();
}

// How many blocks an original has. The rest after its last whole sector is in
// the last one, which is its only one if it has no whole sector.
uint64_t BlockCount(uint64_t size) {
  uint64_t sectors = size / kSubchannelBytes;
  uint64_t blocks = (sectors + kBlockSectors - 1) / kBlockSectors;
  return blocks == 0 && size != 0 ? 1 : blocks;
}

// Of the block's original.
size_t BlockSize(uint64_t size, uint64_t block) {
  uint64_t begin = block * kBlockBytes;
  return static_cast<size_t>(block + 1 == BlockCount(size) ? size - begin
                                                           : kBlockBytes);
}

SubchannelSector Difference(const SubchannelSector &a,
                            std::span<const uint8_t, kSubchannelBytes> b) {
  SubchannelSector difference;
  absl::c_transform(a, b, difference.begin(), [](uint8_t x, uint8_t y) {
    return static_cast<uint8_t>(x ^ y);
  });
  return difference;
}

// The kinds and the differences.
Bytes PredictedForm(std::span<const uint8_t> original) {
  size_t sectors = original.size() / kSubchannelBytes;
  Bytes out(sectors);
  out.reserve(sectors + original.size());
  SubchannelPredictor predictor;
  for (size_t i = 0; i < sectors; ++i) {
    std::span<const uint8_t, kSubchannelBytes> sector =
        original.subspan(i * kSubchannelBytes).first<kSubchannelBytes>();
    SubchannelSector best;
    std::ptrdiff_t most = -1;
    for (uint8_t kind = 0; kind < kSubchannelKinds; ++kind) {
      SubchannelSector difference = Difference(
          predictor.Predict(static_cast<SubchannelKind>(kind)), sector);
      std::ptrdiff_t zeros = absl::c_count(difference, 0);
      if (zeros <= most) continue;
      most = zeros;
      best = difference;
      out[i] = kind;
    }
    out.insert(out.end(), best.begin(), best.end());
    predictor.Update(sector);
  }
  std::span<const uint8_t> rest = original.subspan(sectors * kSubchannelBytes);
  out.insert(out.end(), rest.begin(), rest.end());
  return out;
}

// The reverse, of `form`, which is as long as that of `out.size()` bytes.
absl::Status Restore(std::span<const uint8_t> form, std::span<uint8_t> out) {
  size_t sectors = out.size() / kSubchannelBytes;
  std::span<const uint8_t> kinds = form.first(sectors);
  form = form.subspan(sectors);
  SubchannelPredictor predictor;
  for (uint8_t kind : kinds) {
    if (kind >= kSubchannelKinds) {
      return absl::DataLossError("unknown kind of a sector's subchannel data");
    }
    SubchannelSector sector =
        Difference(predictor.Predict(static_cast<SubchannelKind>(kind)),
                   form.first<kSubchannelBytes>());
    predictor.Update(sector);
    absl::c_copy(sector, out.begin());
    form = form.subspan(kSubchannelBytes);
    out = out.subspan(kSubchannelBytes);
  }
  absl::c_copy(form, out.begin());
  return absl::OkStatus();
}

// `data` itself if LZMA does not make it shorter.
absl::StatusOr<Bytes> Compress(Bytes data) {
  CLzmaEncProps props;
  LzmaEncProps_Init(&props);
  props.level = 9;
  props.lc = kLiteralContextBits;
  props.lp = kLiteralPositionBits;
  props.pb = kPositionBits;
  props.fb = 273;
  props.dictSize = kDictionaryBytes;
  props.numThreads = 1;
  Bytes packed(data.size());
  size_t size = packed.size();
  std::array<Byte, LZMA_PROPS_SIZE> written;
  size_t written_size = written.size();
  SRes result =
      LzmaEncode(packed.data(), &size, data.data(), data.size(), &props,
                 written.data(), &written_size, /*writeEndMark=*/0,
                 /*progress=*/nullptr, SdkAllocator(), SdkAllocator());
  if (result == SZ_ERROR_OUTPUT_EOF) return data;
  RETURN_IF_ERROR(SdkStatus(result, "compress subchannel data"));
  if (size >= data.size()) return data;
  packed.resize(size);
  return packed;
}

absl::Status Decompress(std::span<const uint8_t> packed,
                        std::span<uint8_t> out) {
  if (packed.size() == out.size()) {
    absl::c_copy(packed, out.begin());
    return absl::OkStatus();
  }
  std::array<Byte, LZMA_PROPS_SIZE> props = {
      (kPositionBits * 5 + kLiteralPositionBits) * 9 + kLiteralContextBits};
  for (size_t i = 0; i < 4; ++i) {
    props[i + 1] = static_cast<Byte>(kDictionaryBytes >> (8 * i));
  }
  size_t made = out.size();
  size_t used = packed.size();
  ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
  SRes result =
      LzmaDecode(out.data(), &made, packed.data(), &used, props.data(),
                 props.size(), LZMA_FINISH_END, &status, SdkAllocator());
  RETURN_IF_ERROR(SdkStatus(result, "decompress subchannel data"));
  if (made != out.size() || used != packed.size()) {
    return absl::DataLossError("subchannel data of the wrong length");
  }
  return absl::OkStatus();
}

absl::Status WriteAll(const bedrock::FileDescriptor &file, uint64_t offset,
                      std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::pwrite(file, data.data(), data.size(),
                                               static_cast<off_t>(offset)));
    data = data.subspan(count);
    offset += count;
  }
  return absl::OkStatus();
}

absl::Status ReadAll(const bedrock::FileDescriptor &file, uint64_t offset,
                     std::span<uint8_t> out) {
  FileSource source(file, offset, out.size());
  return ReadUpTo(source, out).status();
}

}  // namespace

absl::StatusOr<uint64_t> WriteSubchannel(ByteSource &original, uint64_t size,
                                         const bedrock::FileDescriptor &out) {
  if (size > kMaxBytes) {
    return absl::InvalidArgumentError("far more subchannel data than a CD has");
  }
  Bytes header(kMagic.begin(), kMagic.end());
  header.push_back(kVersion);
  AppendNumber(header, size, 8);
  uint64_t end = kHeaderBytes + BlockCount(size) * kSizeBytes;
  for (uint64_t i = 0; i < BlockCount(size); ++i) {
    Bytes bytes(BlockSize(size, i));
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(original, bytes));
    if (count != bytes.size()) {
      return absl::InvalidArgumentError("less subchannel data than was said");
    }
    Bytes block;
    AppendNumber(block, CrcOf(bytes), kCrcBytes);
    ASSIGN_OR_RETURN(Bytes packed, Compress(PredictedForm(bytes)));
    block.insert(block.end(), packed.begin(), packed.end());
    RETURN_IF_ERROR(WriteAll(out, end, block));
    AppendNumber(header, block.size(), kSizeBytes);
    end += block.size();
  }
  std::array<uint8_t, 1> more;
  ASSIGN_OR_RETURN(size_t left, original.Read(more));
  if (left != 0) {
    return absl::InvalidArgumentError("more subchannel data than was said");
  }
  RETURN_IF_ERROR(WriteAll(out, 0, header));
  return end;
}

absl::StatusOr<SubchannelReader> SubchannelReader::Open(
    const bedrock::FileDescriptor &file) {
  ASSIGN_OR_RETURN(struct stat stat, bedrock::syscalls::fstat(file));
  uint64_t file_bytes = static_cast<uint64_t>(stat.st_size);
  std::array<uint8_t, kHeaderBytes> header;
  if (file_bytes < header.size()) {
    return absl::InvalidArgumentError("not refold's subchannel data");
  }
  RETURN_IF_ERROR(ReadAll(file, 0, header));
  if (!absl::c_equal(std::span(header).first<kMagic.size()>(), kMagic)) {
    return absl::InvalidArgumentError("not refold's subchannel data");
  }
  if (header[kMagic.size()] != kVersion) {
    return absl::UnimplementedError("another version of subchannel data");
  }
  uint64_t size = NumberOf(std::span(header).subspan<8>());
  uint64_t blocks = BlockCount(size);
  // The table bounds the memory that a damaged length can ask for.
  if (size > kMaxBytes || blocks > (file_bytes - header.size()) / kSizeBytes) {
    return absl::DataLossError("the length of the subchannel data is damaged");
  }
  Bytes table(blocks * kSizeBytes);
  RETURN_IF_ERROR(ReadAll(file, header.size(), table));
  SubchannelReader reader(file, size);
  uint64_t end = header.size() + table.size();
  for (uint64_t i = 0; i < blocks; ++i) {
    uint32_t bytes = static_cast<uint32_t>(
        NumberOf(std::span(table).subspan(i * kSizeBytes, kSizeBytes)));
    size_t original = BlockSize(size, i);
    size_t most = kCrcBytes + original / kSubchannelBytes + original;
    if (bytes <= kCrcBytes || bytes > most) {
      return absl::DataLossError("the table of the subchannel data is damaged");
    }
    reader.blocks_.push_back({.offset = end, .size = bytes});
    end += bytes;
  }
  if (end != file_bytes) {
    return absl::DataLossError("the subchannel data has the wrong length");
  }
  return reader;
}

absl::Status SubchannelReader::Load(size_t block) {
  if (loaded_ == block) return absl::OkStatus();
  loaded_.reset();
  Bytes packed(blocks_[block].size);
  RETURN_IF_ERROR(ReadAll(*file_, blocks_[block].offset, packed));
  bytes_.resize(BlockSize(size_, block));
  Bytes form(bytes_.size() / kSubchannelBytes + bytes_.size());
  RETURN_IF_ERROR(Decompress(std::span(packed).subspan(kCrcBytes), form));
  RETURN_IF_ERROR(Restore(form, bytes_));
  if (CrcOf(bytes_) != NumberOf(std::span(packed).first(kCrcBytes))) {
    return absl::DataLossError("the CRC-32 of subchannel data does not match");
  }
  loaded_ = block;
  return absl::OkStatus();
}

absl::Status SubchannelReader::Read(uint64_t offset, std::span<uint8_t> out) {
  if (offset > size_ || out.size() > size_ - offset) {
    return absl::OutOfRangeError("a read past the end of the subchannel data");
  }
  while (!out.empty()) {
    // What is left after the last whole sector is in the last block.
    size_t block = static_cast<size_t>(
        std::min<uint64_t>(offset / kBlockBytes, blocks_.size() - 1));
    RETURN_IF_ERROR(Load(block));
    std::span<const uint8_t> bytes =
        std::span(bytes_).subspan(offset - block * kBlockBytes);
    bytes = bytes.first(std::min(bytes.size(), out.size()));
    absl::c_copy(bytes, out.begin());
    out = out.subspan(bytes.size());
    offset += bytes.size();
  }
  return absl::OkStatus();
}

}  // namespace refold
