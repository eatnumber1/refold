// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_run.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "preflate_block_decoder.h"
#include "preflate_block_reencoder.h"
#include "preflate_decoder.h"
#include "preflate_reencoder.h"
#include "preflate_statistical_codec.h"
#include "preflate_token.h"
#include "preflate_token_predictor.h"  // IWYU pragma: keep
#include "preflate_tree_predictor.h"   // IWYU pragma: keep
#include "refold/core/bytes.h"
#include "support/bitstream.h"
#include "support/memstream.h"
#include "support/outputcachestream.h"
#include "zlib.h"

namespace refold {
namespace {

// A run ends at the first end of a block after so many bytes of either kind.
constexpr uint64_t kRunBytes = uint64_t{1} << 18;
// A block that goes on for longer than this is not taken: all of it would have
// to be made for a read of one byte.
constexpr uint64_t kMostBlockBytes = uint64_t{1} << 26;
constexpr size_t kInputBytes = size_t{1} << 16;
constexpr size_t kOutputBytes = size_t{1} << 16;

// The first byte of a record: how many bits come before the run's first block,
// from the byte that the run before it did not finish, and the run's kind.
// Those bits are the second byte, if there are any.
constexpr unsigned kBitsMask = 7;
enum class Kind : uint8_t {
  // The rest of the record is the packed bytes.
  kPacked = 0,
  // The rest is preflate's, and the run does not end its stream, or does.
  kInside = 1,
  kLast = 2,
};
constexpr unsigned kKindShift = 3;

using ByteVector = std::vector<uint8_t>;

class RecordWriter : public PreflateDecoderTask::Handler {
 public:
  uint32_t setModel(const PreflateStatisticsCounter &counters,
                    const PreflateParameters &parameters) override {
    return encoder_.addModel(counters, parameters);
  }
  bool beginEncoding(uint32_t /*run*/, PreflatePredictionEncoder &codec,
                     uint32_t model) override {
    return encoder_.beginMetaBlockWithModel(codec, model);
  }
  bool endEncoding(uint32_t /*run*/, PreflatePredictionEncoder &codec,
                   size_t unpacked_size) override {
    return encoder_.endMetaBlock(codec, unpacked_size);
  }
  void markProgress() override {}

  ByteVector Finish() { return encoder_.finish(); }

 private:
  PreflateMetaEncoder encoder_;
};

class RecordReader : public PreflateReencoderTask::Handler {
 public:
  RecordReader(const ByteVector &record, size_t unpacked_size, bool is_last,
               BitOutputStream &out)
      : decoder_(record, unpacked_size), is_last_(is_last), out_(out) {}

  bool ok() const { return !decoder_.error(); }

  bool beginDecoding(uint32_t run, PreflatePredictionDecoder &codec,
                     PreflateParameters &parameters) override {
    return decoder_.beginMetaBlock(codec, parameters, run);
  }
  bool endDecoding(uint32_t /*run*/, PreflatePredictionDecoder &codec,
                   std::vector<PreflateTokenBlock> &&blocks,
                   ByteVector &&unpacked, size_t window, size_t padding_bits,
                   size_t padding) override {
    if (!decoder_.endMetaBlock(codec)) return false;
    PreflateBlockReencoder encoder(out_, unpacked, window);
    for (size_t i = 0; i < blocks.size(); ++i) {
      if (!encoder.writeBlock(blocks[i], is_last_ && i + 1 == blocks.size())) {
        return false;
      }
    }
    out_.put(padding, static_cast<unsigned>(padding_bits));
    return true;
  }
  void markProgress() override {}

 private:
  PreflateMetaDecoder decoder_;
  bool is_last_;
  BitOutputStream &out_;
};

// The place of a bit in a stream.
struct BitPlace {
  uint64_t byte = 0;
  unsigned bit = 0;
};

// What preflate records of the blocks between two bits of `packed`, which
// begins at the byte of the first one. nullopt if it cannot.
std::optional<ByteVector> Preflate(std::span<const uint8_t> packed,
                                   unsigned first_bit, uint64_t end_bit,
                                   bool is_last,
                                   std::span<const uint8_t> unpacked,
                                   size_t window) {
  MemStream in(ByteVector(packed.begin(), packed.end()));
  BitInputStream bits(in);
  // Not skip, which passes over nothing before the first read.
  if (first_bit != 0) bits.get(first_bit);
  MemStream nowhere;
  OutputCacheStream out(nowhere);
  out.write(unpacked.data(), window);
  PreflateBlockDecoder decoder(bits, out);
  std::vector<PreflateTokenBlock> blocks;
  bool ended = false;
  while (!ended && bits.bitPos() < end_bit) {
    if (!decoder.readBlock(blocks.emplace_back(), ended)) return std::nullopt;
  }
  if (ended != is_last || bits.bitPos() != end_bit ||
      !std::equal(unpacked.begin(), unpacked.end(), out.cacheData(0),
                  out.cacheEnd())) {
    return std::nullopt;
  }
  uint32_t padding = 0;
  if (is_last) padding = static_cast<uint32_t>(bits.get(-end_bit % 8));

  RecordWriter writer;
  PreflateDecoderTask task(writer, 0, std::move(blocks),
                           ByteVector(unpacked.begin(), unpacked.end()), window,
                           is_last, padding);
  if (!task.analyze() || !task.encode()) return std::nullopt;
  return writer.Finish();
}

// By definition.
constexpr unsigned kByteBits = 8;

// Of a run, as DeflateRun::searched has it.
constexpr uint64_t kStart = 1'000;

struct MadeRun {
  std::vector<uint8_t> packed;
  // As in DeflateRun.
  uint64_t searched = 0;
};

// As RebuildRun.
absl::StatusOr<MadeRun> MakeRun(std::span<const uint8_t> unpacked,
                                size_t window, std::string_view record) {
  absl::Status damaged =
      absl::DataLossError("A damaged record of a Deflate stream");
  if (record.empty() || unpacked.size() < window) return damaged;
  auto first = static_cast<uint8_t>(record.front());
  record.remove_prefix(1);
  unsigned bit_count = first & kBitsMask;
  auto kind = static_cast<Kind>(first >> kKindShift);
  if (kind == Kind::kPacked) {
    return MadeRun{.packed = {record.begin(), record.end()}};
  }
  if (kind != Kind::kInside && kind != Kind::kLast) return damaged;

  MemStream out;
  BitOutputStream bits(out);
  if (bit_count != 0) {
    if (record.empty()) return damaged;
    bits.put(static_cast<uint8_t>(record.front()), bit_count);
    record.remove_prefix(1);
  }
  ByteVector choices(record.begin(), record.end());
  bool is_last = kind == Kind::kLast;
  RecordReader reader(choices, unpacked.size() - window, is_last, bits);
  if (!reader.ok()) return damaged;
  PreflateReencoderTask task(
      reader, 0, ByteVector(unpacked.begin(), unpacked.end()), window, is_last);
  if (!task.decodeAndRepredict() || !task.reencode()) return damaged;
  bool has_part_of_byte = bits.bitPos() % kByteBits != 0;
  bits.flush();
  ByteVector packed = out.extractData();
  if (!is_last && has_part_of_byte) packed.pop_back();
  return MadeRun{.packed = std::move(packed),
                 .searched = kStart + task.searched()};
}

// A run whose packed bytes are `packed`, all but the last if it ends inside it.
DeflateRun RunOf(std::span<const uint8_t> packed, unsigned first_bit,
                 uint64_t end_bit, bool is_last,
                 std::span<const uint8_t> unpacked, size_t window) {
  size_t whole = is_last ? packed.size() : end_bit / kByteBits;
  std::span<const uint8_t> made = packed.first(whole);
  DeflateRun run = {.unpacked_size = unpacked.size() - window,
                    .packed_size = whole};
  // Nothing to foresee, and preflate counts on something.
  if (unpacked.size() > window) {
    std::optional<ByteVector> choices =
        Preflate(packed, first_bit, end_bit, is_last, unpacked, window);
    if (choices.has_value() && choices->size() < whole) {
      Kind kind = is_last ? Kind::kLast : Kind::kInside;
      run.record = {static_cast<char>(
          static_cast<unsigned>(kind) << kKindShift | first_bit)};
      if (first_bit != 0) {
        run.record += static_cast<char>(packed[0] & ((1U << first_bit) - 1));
      }
      run.record.append(choices->begin(), choices->end());
      absl::StatusOr<MadeRun> again = MakeRun(unpacked, window, run.record);
      if (again.ok() && absl::c_equal(again->packed, made)) {
        run.searched = again->searched;
        return run;
      }
    }
  }
  run.record = {static_cast<char>(Kind::kPacked)};
  run.record.append(made.begin(), made.end());
  return run;
}

class Splitting {
 public:
  Splitting(const Bytes &packed, RunVisitor run)
      : packed_(packed), run_(run), input_(kInputBytes) {}

  absl::StatusOr<SplitStream> Run();

 private:
  // Unpacks up to the next end of a block, or to that of the stream, which is
  // `ended_`. kDataLoss if there is none.
  absl::Status NextBlock();
  // Makes a run of what lies before the end of the last block.
  absl::Status EndRun();

  const Bytes &packed_;
  RunVisitor run_;
  z_stream stream_{};
  ByteVector input_;
  // How much of `packed_` was given to zlib.
  uint64_t read_ = 0;
  // The window of the run that is being collected, and what it unpacks to.
  ByteVector unpacked_;
  size_t window_ = 0;
  BitPlace begin_;
  // The end of the last block, and how much of unpacked_ is before it.
  BitPlace end_;
  size_t end_unpacked_ = 0;
  bool ended_ = false;
  SplitStream split_;
};

absl::Status Splitting::NextBlock() {
  constexpr int kAtEnd = 128;
  constexpr int kInLast = 64;
  constexpr int kBitsLeft = 7;
  while (true) {
    if (unpacked_.size() - end_unpacked_ > kMostBlockBytes ||
        read_ - end_.byte > kMostBlockBytes) {
      return absl::DataLossError("A block of a Deflate stream is too long");
    }
    if (stream_.avail_in == 0 && read_ < packed_.size()) {
      size_t count = std::min<uint64_t>(input_.size(), packed_.size() - read_);
      RETURN_IF_ERROR(packed_.ReadAt(read_, std::span(input_).first(count)));
      read_ += count;
      stream_.next_in = input_.data();
      stream_.avail_in = static_cast<uInt>(count);
    }
    size_t size = unpacked_.size();
    unpacked_.resize(size + kOutputBytes);
    stream_.next_out = std::span(unpacked_).subspan(size).data();
    stream_.avail_out = kOutputBytes;
    int result = inflate(&stream_, Z_BLOCK);
    unpacked_.resize(unpacked_.size() - stream_.avail_out);
    if (result == Z_MEM_ERROR) {
      return absl::ResourceExhaustedError("No memory for zlib");
    }
    if (result == Z_BUF_ERROR && read_ == packed_.size()) {
      return absl::DataLossError("A Deflate stream is cut");
    }
    if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR) {
      return absl::DataLossError("A Deflate stream is damaged");
    }
    ended_ = result == Z_STREAM_END;
    uint64_t taken = read_ - stream_.avail_in;
    // The end of its last block was found before.
    if (ended_) return absl::OkStatus();
    if ((stream_.data_type & kAtEnd) == 0) continue;
    unsigned left = static_cast<unsigned>(stream_.data_type & kBitsLeft);
    BitPlace place = {.byte = left == 0 ? taken : taken - 1,
                      .bit = left == 0 ? 0 : 8 - left};
    end_ = place;
    end_unpacked_ = unpacked_.size();
    // The stream ends with the rest of this byte, which zlib takes next.
    if ((stream_.data_type & kInLast) != 0) continue;
    return absl::OkStatus();
  }
}

absl::Status Splitting::EndRun() {
  uint64_t packed_end = end_.byte + (end_.bit == 0 ? 0 : 1);
  if (packed_end == begin_.byte) return absl::OkStatus();
  ByteVector packed(packed_end - begin_.byte);
  RETURN_IF_ERROR(packed_.ReadAt(begin_.byte, packed));
  std::span<const uint8_t> unpacked =
      std::span<const uint8_t>(unpacked_).first(end_unpacked_);
  DeflateRun run =
      RunOf(packed, begin_.bit, (end_.byte - begin_.byte) * 8 + end_.bit,
            ended_, unpacked, window_);
  split_.packed_size += run.packed_size;
  split_.unpacked_size += run.unpacked_size;
  RETURN_IF_ERROR(run_(std::move(run), unpacked.subspan(window_)));

  size_t kept = std::min(end_unpacked_, kDeflateWindow);
  unpacked_.erase(
      unpacked_.begin(),
      unpacked_.begin() + static_cast<ptrdiff_t>(end_unpacked_ - kept));
  window_ = kept;
  end_unpacked_ = kept;
  begin_ = end_;
  return absl::OkStatus();
}

absl::StatusOr<SplitStream> Splitting::Run() {
  // Negative: without zlib's own header.
  if (inflateInit2(&stream_, -MAX_WBITS) != Z_OK) {
    return absl::ResourceExhaustedError("No memory for zlib");
  }
  absl::Cleanup end = [this] { inflateEnd(&stream_); };
  while (!ended_) {
    absl::Status next = NextBlock();
    if (!next.ok() && next.code() != absl::StatusCode::kDataLoss) return next;
    if (!next.ok() || ended_ || end_unpacked_ - window_ >= kRunBytes ||
        end_.byte - begin_.byte >= kRunBytes) {
      RETURN_IF_ERROR(EndRun());
    }
    if (!next.ok()) {
      split_.rest = std::move(next);
      break;
    }
  }
  return std::move(split_);
}

}  // namespace

absl::StatusOr<SplitStream> SplitDeflate(const Bytes &packed, RunVisitor run) {
  return Splitting(packed, run).Run();
}

absl::StatusOr<std::vector<uint8_t>> RebuildRun(
    std::span<const uint8_t> unpacked, size_t window, std::string_view record) {
  absl::StatusOr<MadeRun> made = MakeRun(unpacked, window, record);
  if (!made.ok()) return made.status();
  return std::move(made->packed);
}

}  // namespace refold
