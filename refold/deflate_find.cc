// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_find.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/gcz.h"
#include "zlib.h"

namespace refold {
namespace {

// Random bytes are no Deflate stream for so long.
constexpr uint64_t kSureBytes = uint64_t{1} << 16;
constexpr size_t kHeaderBytes = 2;
constexpr size_t kReadBytes = size_t{1} << 20;
// The search ends after so much work on what turns out to be no stream, and so
// many bytes more for each byte of the file. Other files stay far below.
constexpr uint64_t kMostWasted = uint64_t{1} << 26;
constexpr uint64_t kMostWastedPerByte = 16;
// What a read of a chunk's head counts as.
constexpr uint64_t kChunkWork = uint64_t{1} << 10;

enum class Checksum : uint8_t { kAdler32, kCrc32 };

uint32_t BigEndian(std::span<const uint8_t> bytes) {
  uint32_t value = 0;
  for (uint8_t byte : bytes) value = value << 8 | byte;
  return value;
}

// The header is a multiple of 31, and says the method, how far matches reach,
// and whether the reader has to know a dictionary.
bool IsZlibHeader(uint8_t first, uint8_t second) {
  constexpr unsigned kMethodAndTopBit = 0x8F;
  constexpr unsigned kDeflated = 8;
  constexpr unsigned kHasDictionary = 0x20;
  return (first & kMethodAndTopBit) == kDeflated &&
         (second & kHasDictionary) == 0 && (first * 256U + second) % 31 == 0;
}

class Finder {
 public:
  Finder(const std::shared_ptr<const Bytes> &bytes, uint64_t most_unpacked)
      : bytes_(bytes), most_unpacked_(most_unpacked) {}
  Finder(const Finder &) = delete;
  Finder &operator=(const Finder &) = delete;
  ~Finder() { inflateEnd(&stream_); }

  absl::StatusOr<std::vector<FoundDeflate>> Run();

 private:
  // How long the stream is that begins at `offset`, or nullopt if there is
  // none. `first` are its first bytes, or none.
  absl::StatusOr<std::optional<uint64_t>> SizeOfStream(
      const Bytes &bytes, uint64_t offset, Checksum checksum,
      std::span<const uint8_t> first);
  // Where the stream of a gzip member begins, whose header is at `offset`.
  absl::StatusOr<std::optional<uint64_t>> EndOfGzipHeader(uint64_t offset);
  // Each of these adds the stream with this beginning, and returns where it
  // ends, or nullopt if there is none.
  absl::StatusOr<std::optional<uint64_t>> TakeGzip(uint64_t offset);
  absl::StatusOr<std::optional<uint64_t>> TakeZlib(
      uint64_t offset, std::span<const uint8_t> first);
  absl::StatusOr<std::optional<uint64_t>> TakePng(uint64_t offset);

  const std::shared_ptr<const Bytes> &bytes_;
  const uint64_t most_unpacked_;
  // Bytes that were read or unpacked for nothing.
  uint64_t wasted_ = 0;
  z_stream stream_{};
  std::vector<uint8_t> input_ = std::vector<uint8_t>(kSureBytes);
  std::vector<uint8_t> output_ = std::vector<uint8_t>(4 * kSureBytes);
  std::vector<FoundDeflate> found_;
};

absl::StatusOr<std::optional<uint64_t>> Finder::SizeOfStream(
    const Bytes &bytes, uint64_t offset, Checksum checksum,
    std::span<const uint8_t> first) {
  if (inflateReset(&stream_) != Z_OK) {
    return absl::InternalError("zlib lost its state");
  }
  bool is_crc = checksum == Checksum::kCrc32;
  uLong sum = is_crc ? crc32(0, nullptr, 0) : adler32(0, nullptr, 0);
  uint64_t read = first.size();
  uint64_t unpacked = 0;
  std::ranges::copy(first, input_.begin());
  size_t count = first.size();
  while (true) {
    if (count == 0) {
      count = std::min<uint64_t>(input_.size(), bytes.size() - offset - read);
      RETURN_IF_ERROR(
          bytes.ReadAt(offset + read, std::span(input_).first(count)));
      read += count;
    }
    stream_.next_in = input_.data();
    stream_.avail_in = static_cast<uInt>(count);
    bool is_at_end = count == 0;
    count = 0;
    int result = Z_OK;
    do {
      stream_.next_out = output_.data();
      stream_.avail_out = static_cast<uInt>(output_.size());
      result = inflate(&stream_, Z_NO_FLUSH);
      uInt made = static_cast<uInt>(output_.size()) - stream_.avail_out;
      sum = is_crc ? crc32(sum, output_.data(), made)
                   : adler32(sum, output_.data(), made);
      unpacked += made;
    } while (result == Z_OK && stream_.avail_out == 0 &&
             unpacked <= most_unpacked_);
    if (result == Z_MEM_ERROR) {
      return absl::ResourceExhaustedError("No memory for zlib");
    }
    uint64_t size = read - stream_.avail_in;
    if (unpacked > most_unpacked_) {
      wasted_ += read + unpacked;
      return std::nullopt;
    }
    if (result == Z_STREAM_END) {
      std::array<uint8_t, 4> wanted;
      if (bytes.size() - offset - size >= wanted.size()) {
        RETURN_IF_ERROR(bytes.ReadAt(offset + size, wanted));
        // gzip has the lowest byte first.
        if (is_crc) std::ranges::reverse(wanted);
        if (BigEndian(wanted) == sum) return size;
      }
    }
    bool is_over = is_at_end || (result != Z_OK && result != Z_BUF_ERROR);
    if (is_over) {
      if (size >= kSureBytes) return size;
      // Most tries end in the bytes that were there already.
      wasted_ += (read == first.size() ? size : read) + unpacked;
      return std::nullopt;
    }
  }
}

absl::StatusOr<std::optional<uint64_t>> Finder::EndOfGzipHeader(
    uint64_t offset) {
  constexpr size_t kFixedBytes = 10;
  constexpr unsigned kHasCheck = 2;
  constexpr unsigned kHasMore = 4;
  constexpr unsigned kHasName = 8;
  constexpr unsigned kHasComment = 16;
  constexpr unsigned kNotInUse = 0xE0;
  // Longer names are none.
  constexpr size_t kMostNameBytes = size_t{1} << 12;

  std::array<uint8_t, kFixedBytes> fixed;
  if (bytes_->size() - offset < fixed.size()) return std::nullopt;
  RETURN_IF_ERROR(bytes_->ReadAt(offset, fixed));
  unsigned flags = fixed[3];
  if ((flags & kNotInUse) != 0) return std::nullopt;
  uint64_t end = offset + fixed.size();
  if ((flags & kHasMore) != 0) {
    std::array<uint8_t, 2> size;
    if (bytes_->size() - end < size.size()) return std::nullopt;
    RETURN_IF_ERROR(bytes_->ReadAt(end, size));
    end += size.size() + size[0] + size[1] * 256U;
  }
  for (unsigned flag : {kHasName, kHasComment}) {
    if ((flags & flag) == 0) continue;
    if (end >= bytes_->size()) return std::nullopt;
    std::vector<uint8_t> name(
        std::min<uint64_t>(kMostNameBytes, bytes_->size() - end));
    RETURN_IF_ERROR(bytes_->ReadAt(end, name));
    auto zero = std::ranges::find(name, 0);
    if (zero == name.end()) return std::nullopt;
    end += static_cast<uint64_t>(zero - name.begin()) + 1;
  }
  if ((flags & kHasCheck) != 0) end += 2;
  if (end >= bytes_->size()) return std::nullopt;
  return end;
}

absl::StatusOr<std::optional<uint64_t>> Finder::TakeGzip(uint64_t offset) {
  ASSIGN_OR_RETURN(std::optional<uint64_t> begin, EndOfGzipHeader(offset));
  if (!begin.has_value()) return std::nullopt;
  ASSIGN_OR_RETURN(std::optional<uint64_t> size,
                   SizeOfStream(*bytes_, *begin, Checksum::kCrc32, {}));
  if (!size.has_value()) return std::nullopt;
  found_.push_back(
      {.stretches = {{.offset = *begin, .size = *size}}, .is_gzip = true});
  return *begin + *size;
}

absl::StatusOr<std::optional<uint64_t>> Finder::TakeZlib(
    uint64_t offset, std::span<const uint8_t> first) {
  ASSIGN_OR_RETURN(
      std::optional<uint64_t> size,
      SizeOfStream(*bytes_, offset + kHeaderBytes, Checksum::kAdler32, first));
  if (!size.has_value()) return std::nullopt;
  found_.push_back(
      {.stretches = {{.offset = offset + kHeaderBytes, .size = *size}}});
  return offset + kHeaderBytes + *size;
}

absl::StatusOr<std::optional<uint64_t>> Finder::TakePng(uint64_t offset) {
  constexpr size_t kSignatureBytes = 8;
  constexpr size_t kChecksumBytes = 4;
  constexpr std::string_view kPicture = "IDAT";

  std::vector<DeflateStretch> stretches;
  std::vector<std::shared_ptr<const Bytes>> slices;
  uint64_t work = kChunkWork;
  uint64_t at = offset + kSignatureBytes;
  std::array<uint8_t, 8> head;
  while (at < bytes_->size() && bytes_->size() - at >= head.size()) {
    RETURN_IF_ERROR(bytes_->ReadAt(at, head));
    uint64_t size = BigEndian(std::span(head).first<4>());
    at += head.size();
    if (std::ranges::equal(std::span(head).last<4>(),
                           bedrock::BlobOf(kPicture))) {
      size = std::min(size, bytes_->size() - at);
      if (size != 0) {
        stretches.push_back({.offset = at, .size = size});
        ASSIGN_OR_RETURN(slices.emplace_back(), Slice(bytes_, at, size));
      }
    } else if (!stretches.empty() || head[4] < 'A') {
      break;
    }
    at += size + kChecksumBytes;
    work += kChunkWork;
  }
  // It is taken off again if this is a picture.
  wasted_ += work;
  if (stretches.empty()) return std::nullopt;
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> joined,
                   Join(std::move(slices)));
  std::array<uint8_t, kHeaderBytes> header;
  if (joined->size() < header.size()) return std::nullopt;
  RETURN_IF_ERROR(joined->ReadAt(0, header));
  if (!IsZlibHeader(header[0], header[1])) return std::nullopt;
  ASSIGN_OR_RETURN(
      std::optional<uint64_t> size,
      SizeOfStream(*joined, header.size(), Checksum::kAdler32, {}));
  if (!size.has_value()) return std::nullopt;

  wasted_ -= work;
  uint64_t skipped = header.size();
  uint64_t left = *size;
  FoundDeflate &found = found_.emplace_back();
  for (DeflateStretch stretch : stretches) {
    uint64_t skip = std::min(skipped, stretch.size);
    skipped -= skip;
    uint64_t taken = std::min(left, stretch.size - skip);
    left -= taken;
    if (taken == 0) continue;
    found.stretches.push_back({.offset = stretch.offset + skip, .size = taken});
  }
  return found.stretches.back().offset + found.stretches.back().size;
}

absl::StatusOr<std::vector<FoundDeflate>> Finder::Run() {
  constexpr std::string_view kGzip("\x1F\x8B\x08", 3);
  constexpr std::string_view kPng("\x89PNG\r\n\x1A\n", 8);
  // So many bytes behind a header tell nearly all that is no stream.
  constexpr size_t kProbeBytes = 512;

  // Negative: without zlib's own header.
  if (inflateInit2(&stream_, -MAX_WBITS) != Z_OK) {
    return absl::ResourceExhaustedError("No memory for zlib");
  }
  const uint64_t kMost = kMostWasted + kMostWastedPerByte * bytes_->size();
  std::vector<uint8_t> block;
  uint64_t begin = 0;
  while (begin < bytes_->size()) {
    // With what the last headers have of the next block.
    block.resize(
        std::min<uint64_t>(kReadBytes + kProbeBytes, bytes_->size() - begin));
    RETURN_IF_ERROR(bytes_->ReadAt(begin, block));
    std::span<const uint8_t> all = block;
    size_t last = std::min(all.size(), kReadBytes);
    uint64_t next = begin + last;
    for (size_t at = 0; at < last; ++at) {
      std::span<const uint8_t> here = all.subspan(at);
      auto begins_as = [&](std::string_view mark) {
        return here.size() >= mark.size() &&
               std::ranges::equal(here.first(mark.size()),
                                  bedrock::BlobOf(mark));
      };
      std::optional<uint64_t> end;
      if (here.size() > kHeaderBytes && IsZlibHeader(here[0], here[1])) {
        here = here.first(std::min(here.size(), kProbeBytes));
        ASSIGN_OR_RETURN(end, TakeZlib(begin + at, here.subspan(kHeaderBytes)));
      } else if (here[0] == 0x1F && begins_as(kGzip)) {
        ASSIGN_OR_RETURN(end, TakeGzip(begin + at));
      } else if (here[0] == 0x89 && begins_as(kPng)) {
        ASSIGN_OR_RETURN(end, TakePng(begin + at));
      }
      if (wasted_ > kMost) return std::move(found_);
      if (!end.has_value()) continue;
      if (*end >= next) {
        next = *end;
        break;
      }
      at = *end - begin - 1;
    }
    begin = next;
  }
  return std::move(found_);
}

}  // namespace

absl::StatusOr<std::vector<FoundDeflate>> FindDeflate(
    const std::shared_ptr<const Bytes> &bytes, uint64_t most_unpacked) {
  // One that has a plan never comes here. In any other, the first block would
  // be taken for a small disc.
  std::array<uint8_t, kGczHeaderBytes> front;
  if (bytes->size() >= front.size()) {
    RETURN_IF_ERROR(bytes->ReadAt(0, front));
    if (IsGcz(front)) return std::vector<FoundDeflate>();
  }
  return Finder(bytes, most_unpacked).Run();
}

}  // namespace refold
