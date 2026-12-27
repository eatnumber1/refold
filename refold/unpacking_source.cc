// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/unpacking_source.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bzlib.h"
#include "lzma.h"
#include "zlib.h"
#include "zstd.h"
#include "zstd_errors.h"

namespace refold {
namespace {

using namespace std::string_view_literals;

// One read of the file, as in measure.cc.
constexpr size_t kReadChunk = size_t{1} << 20;
// The most that a library is given at once: they count in 32 bits.
constexpr size_t kMostAtOnce = size_t{1} << 30;
constexpr int kMostWindowLog = 30;
constexpr uint64_t kMostDictionary = uint64_t{1} << kMostWindowLog;
// As many bytes as the longest signature has.
constexpr size_t kSignatureBytes = 6;

bool BeginsWith(std::span<const uint8_t> bytes, std::string_view signature) {
  return bytes.size() >= signature.size() &&
         std::ranges::equal(bytes.first(signature.size()),
                            bedrock::BlobOf(signature));
}

absl::Status Damaged(std::string_view program) {
  return absl::DataLossError(absl::StrCat("Damaged ", program, " data"));
}

}  // namespace

class UnpackingSource::Codec {
 public:
  Codec() = default;
  virtual ~Codec();
  Codec(const Codec &) = delete;
  Codec &operator=(const Codec &) = delete;

  virtual bool IsSignature(std::span<const uint8_t> bytes) const = 0;
  virtual absl::Status Begin() = 0;
  // Takes what it uses off the front of `in` and what it makes off that of
  // `out`. Returns whether the stream has ended.
  virtual absl::StatusOr<bool> Step(std::span<const uint8_t> &in,
                                    std::span<uint8_t> &out) = 0;
};

UnpackingSource::Codec::~Codec() = default;

namespace {

class Gzip final : public UnpackingSource::Codec {
 public:
  ~Gzip() override { inflateEnd(&stream_); }

  bool IsSignature(std::span<const uint8_t> bytes) const override {
    return BeginsWith(bytes, "\x1F\x8B\x08"sv);
  }
  absl::Status Begin() override {
    inflateEnd(&stream_);
    stream_ = {};
    // With gzip's header and checksums, and nothing else.
    constexpr int kOnlyGzip = 16;
    if (inflateInit2(&stream_, kOnlyGzip + MAX_WBITS) != Z_OK) {
      return absl::ResourceExhaustedError("No memory for zlib");
    }
    return absl::OkStatus();
  }
  absl::StatusOr<bool> Step(std::span<const uint8_t> &in,
                            std::span<uint8_t> &out) override {
    // zlib only reads it, but does not say so.
    stream_.next_in = const_cast<Bytef *>(in.data());
    stream_.avail_in = static_cast<uInt>(in.size());
    stream_.next_out = out.data();
    stream_.avail_out = static_cast<uInt>(out.size());
    int result = inflate(&stream_, Z_NO_FLUSH);
    in = in.last(stream_.avail_in);
    out = out.last(stream_.avail_out);
    switch (result) {
      case Z_STREAM_END:
        return true;
      case Z_OK:
      // It could do nothing.
      case Z_BUF_ERROR:
        return false;
      case Z_MEM_ERROR:
        return absl::ResourceExhaustedError("No memory for zlib");
      default:
        return Damaged("gzip");
    }
  }

 private:
  z_stream stream_{};
};

class Bzip2 final : public UnpackingSource::Codec {
 public:
  ~Bzip2() override { BZ2_bzDecompressEnd(&stream_); }

  bool IsSignature(std::span<const uint8_t> bytes) const override {
    return BeginsWith(bytes, "BZh"sv);
  }
  absl::Status Begin() override {
    BZ2_bzDecompressEnd(&stream_);
    stream_ = {};
    if (BZ2_bzDecompressInit(&stream_, /*verbosity=*/0, /*small=*/0) != BZ_OK) {
      return absl::ResourceExhaustedError("No memory for bzip2");
    }
    return absl::OkStatus();
  }
  absl::StatusOr<bool> Step(std::span<const uint8_t> &in,
                            std::span<uint8_t> &out) override {
    // bzlib only reads it, but does not say so.
    stream_.next_in =
        const_cast<char *>(reinterpret_cast<const char *>(in.data()));
    stream_.avail_in = static_cast<unsigned>(in.size());
    stream_.next_out = reinterpret_cast<char *>(out.data());
    stream_.avail_out = static_cast<unsigned>(out.size());
    int result = BZ2_bzDecompress(&stream_);
    in = in.last(stream_.avail_in);
    out = out.last(stream_.avail_out);
    switch (result) {
      case BZ_STREAM_END:
        return true;
      case BZ_OK:
        return false;
      case BZ_MEM_ERROR:
        return absl::ResourceExhaustedError("No memory for bzip2");
      default:
        return Damaged("bzip2");
    }
  }

 private:
  bz_stream stream_{};
};

class Xz final : public UnpackingSource::Codec {
 public:
  ~Xz() override { lzma_end(&stream_); }

  bool IsSignature(std::span<const uint8_t> bytes) const override {
    return BeginsWith(bytes, "\xFD\x37zXZ\0"sv);
  }
  absl::Status Begin() override {
    // It counts all of its memory, which is little but for the dictionary.
    constexpr uint64_t kOther = uint64_t{16} << 20;
    if (lzma_stream_decoder(&stream_, kMostDictionary + kOther, 0) != LZMA_OK) {
      return absl::ResourceExhaustedError("No memory for liblzma");
    }
    return absl::OkStatus();
  }
  absl::StatusOr<bool> Step(std::span<const uint8_t> &in,
                            std::span<uint8_t> &out) override {
    stream_.next_in = in.data();
    stream_.avail_in = in.size();
    stream_.next_out = out.data();
    stream_.avail_out = out.size();
    lzma_ret result = lzma_code(&stream_, LZMA_RUN);
    in = in.last(stream_.avail_in);
    out = out.last(stream_.avail_out);
    if (result == LZMA_STREAM_END) return true;
    // The second is that it could do nothing.
    if (result == LZMA_OK || result == LZMA_BUF_ERROR) return false;
    if (result == LZMA_MEM_ERROR) {
      return absl::ResourceExhaustedError("No memory for liblzma");
    }
    if (result == LZMA_MEMLIMIT_ERROR) {
      return absl::UnimplementedError("An xz dictionary of over 1 GiB");
    }
    if (result == LZMA_OPTIONS_ERROR) {
      return absl::UnimplementedError("An xz filter that is not known");
    }
    return Damaged("xz");
  }

 private:
  lzma_stream stream_{};
};

class Zstd final : public UnpackingSource::Codec {
 public:
  Zstd() : context_(ZSTD_createDCtx()) {}
  ~Zstd() override { ZSTD_freeDCtx(context_); }

  bool IsSignature(std::span<const uint8_t> bytes) const override {
    // The second is of a frame that is to be passed over, and has 16 forms.
    return BeginsWith(bytes, "\x28\xB5\x2F\xFD"sv) ||
           (!bytes.empty() && bytes[0] >> 4 == 5 &&
            BeginsWith(bytes.subspan(1), "\x2A\x4D\x18"sv));
  }
  absl::Status Begin() override {
    if (context_ == nullptr) {
      return absl::ResourceExhaustedError("No memory for zstd");
    }
    ZSTD_DCtx_reset(context_, ZSTD_reset_session_only);
    ZSTD_DCtx_setParameter(context_, ZSTD_d_windowLogMax, kMostWindowLog);
    return absl::OkStatus();
  }
  absl::StatusOr<bool> Step(std::span<const uint8_t> &in,
                            std::span<uint8_t> &out) override {
    ZSTD_inBuffer input = {.src = in.data(), .size = in.size(), .pos = 0};
    ZSTD_outBuffer output = {.dst = out.data(), .size = out.size(), .pos = 0};
    size_t result = ZSTD_decompressStream(context_, &output, &input);
    in = in.subspan(input.pos);
    out = out.subspan(output.pos);
    if (ZSTD_isError(result) == 0) return result == 0;
    ZSTD_ErrorCode error = ZSTD_getErrorCode(result);
    if (error == ZSTD_error_memory_allocation) {
      return absl::ResourceExhaustedError("No memory for zstd");
    }
    if (error == ZSTD_error_frameParameter_windowTooLarge) {
      return absl::UnimplementedError("A zstd window of over 1 GiB");
    }
    if (error == ZSTD_error_dictionary_wrong) {
      return absl::UnimplementedError("A zstd dictionary of its own");
    }
    return Damaged("zstd");
  }

 private:
  ZSTD_DCtx *context_;
};

}  // namespace

UnpackingSource::UnpackingSource(std::unique_ptr<Codec> codec,
                                 std::unique_ptr<ByteSource> packed,
                                 const bedrock::TerminationFlag &stop)
    : codec_(std::move(codec)),
      packed_(std::move(packed)),
      stop_(stop),
      buffer_(kReadChunk) {}

UnpackingSource::~UnpackingSource() = default;

absl::StatusOr<std::unique_ptr<UnpackingSource>> UnpackingSource::Create(
    std::string_view program, std::unique_ptr<ByteSource> packed,
    const bedrock::TerminationFlag &stop) {
  std::unique_ptr<Codec> codec;
  if (program == "gzip") {
    codec = std::make_unique<Gzip>();
  } else if (program == "bzip2") {
    codec = std::make_unique<Bzip2>();
  } else if (program == "xz") {
    codec = std::make_unique<Xz>();
  } else if (program == "zstd") {
    codec = std::make_unique<Zstd>();
  } else {
    return absl::InvalidArgumentError("Not a program that is known");
  }
  return absl::WrapUnique(
      new UnpackingSource(std::move(codec), std::move(packed), stop));
}

absl::StatusOr<size_t> UnpackingSource::Read(std::span<uint8_t> out) {
  RETURN_IF_ERROR(status_);
  if (out.empty()) return 0;
  absl::StatusOr<size_t> made =
      TryRead(out.first(std::min(out.size(), kMostAtOnce)));
  status_.Update(made.status());
  return made;
}

absl::StatusOr<size_t> UnpackingSource::TryRead(std::span<uint8_t> out) {
  while (true) {
    if (!in_stream_ && !ended_) RETURN_IF_ERROR(BeginStream());
    if (ended_) return 0;
    std::span<const uint8_t> in = input();
    std::span<uint8_t> left = out;
    absl::StatusOr<bool> end = codec_->Step(in, left);
    bool used = in.size() != input().size();
    input_begin_ = input_end_ - in.size();
    size_t made = out.size() - left.size();
    if (!end.ok()) {
      if (made == 0) return end.status();
      status_ = end.status();
      return made;
    }
    if (*end) in_stream_ = false;
    if (made > 0) return made;
    if (*end || used) continue;
    ASSIGN_OR_RETURN(bool more, Refill());
    if (!more) return absl::DataLossError("The compressed data is cut");
  }
}

absl::Status UnpackingSource::BeginStream() {
  bool more = true;
  while (true) {
    // xz pads its streams with zeros. After the others they are nothing, too.
    while (!is_first_ && input_begin_ < input_end_ &&
           buffer_[input_begin_] == 0) {
      ++input_begin_;
    }
    if (input().size() >= kSignatureBytes || !more) break;
    ASSIGN_OR_RETURN(more, Refill());
  }
  if (codec_->IsSignature(input())) {
    is_first_ = false;
    in_stream_ = true;
    return codec_->Begin();
  }
  if (is_first_) return absl::DataLossError("The compressed data is cut");
  ended_ = true;
  return absl::OkStatus();
}

absl::StatusOr<bool> UnpackingSource::Refill() {
  if (stop_.IsSet()) return absl::CancelledError("Stopped by a signal");
  std::span<const uint8_t> rest = input();
  std::copy(rest.begin(), rest.end(), buffer_.begin());
  input_end_ = rest.size();
  input_begin_ = 0;
  std::span<uint8_t> room = std::span(buffer_).subspan(input_end_);
  ASSIGN_OR_RETURN(size_t count, packed_->Read(room));
  ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
  hash_.Update(room.first(count));
  ASSIGN_OR_RETURN(Clocks end, ReadClocks());
  hash_clocks_ += end - begin;
  input_end_ += count;
  return count > 0;
}

absl::StatusOr<std::string> UnpackingSource::HashPacked() {
  bool more = true;
  while (more) {
    bytes_after_end_ += static_cast<uint64_t>(
        absl::c_count_if(input(), [](uint8_t byte) { return byte != 0; }));
    input_begin_ = input_end_;
    ASSIGN_OR_RETURN(more, Refill());
  }
  return hash_.Hex();
}

absl::StatusOr<bool> IsTar(ByteSource &source) {
  constexpr size_t kBlockBytes = 512;
  // More than any program writes for an archive of nothing.
  constexpr size_t kMostZeros = size_t{1} << 20;
  constexpr size_t kChecksum = 148;
  constexpr size_t kChecksumBytes = 8;
  std::array<uint8_t, kBlockBytes> block{};
  auto is_zero = [](uint8_t byte) { return byte == 0; };
  size_t zeros = 0;
  while (true) {
    ASSIGN_OR_RETURN(size_t count, ReadUpTo(source, block));
    // An archive is whole blocks.
    if (count < block.size()) return zeros > 0 && count == 0;
    if (!absl::c_all_of(block, is_zero)) break;
    zeros += count;
    if (zeros > kMostZeros) return false;
  }
  if (zeros > 0) return false;
  // Its own bytes count as spaces. Some old programs added up signed ones.
  int64_t sum = 0;
  int64_t signed_sum = 0;
  uint64_t expected = 0;
  bool has_digits = false;
  for (size_t i = 0; i < block.size(); ++i) {
    bool is_own = i >= kChecksum && i < kChecksum + kChecksumBytes;
    uint8_t byte = is_own ? uint8_t{' '} : block[i];
    sum += byte;
    signed_sum += static_cast<int8_t>(byte);
  }
  for (uint8_t byte : std::span(block).subspan<kChecksum, kChecksumBytes>()) {
    if (byte >= '0' && byte <= '7') {
      expected = expected * 8 + (byte - '0');
      has_digits = true;
    } else if (has_digits || byte != ' ') {
      break;
    }
  }
  int64_t written = static_cast<int64_t>(expected);
  return has_digits && (written == sum || written == signed_sum);
}

}  // namespace refold
