// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/measure.h"

#include <time.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/span.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/deflate_source.h"
#include "refold/lzma_source.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/shared_stream.h"
#include "refold/zlib_matcher.h"

namespace refold {
namespace {

// The output between two looks at the clock, and at the flag.
constexpr size_t kStep = size_t{1} << 20;
// One read of the file: long, as other programs use the disk at the same time.
constexpr size_t kReadChunk = size_t{1} << 20;
// The output that a metered decoder makes at a time, and the packed bytes that
// must wait for it before it does. They are enough for that output, so it is
// the decoder of the block that reads the file and whose clock runs meanwhile,
// and it is never left behind: what one has read is kept until all have.
constexpr size_t kMeteredStep = size_t{1} << 16;
constexpr uint64_t kEnoughWaiting = uint64_t{1} << 20;
// The most that a stream's meters keep of the bytes that they compress.
constexpr uint64_t kMostKept = uint64_t{1} << 30;
// How much of a Deflate stream zlib makes again. One that is the same for this
// long can hardly differ later.
constexpr uint64_t kMostRecompressed = uint64_t{64} << 20;
// Buffers, zlib's encoders, and the bookkeeping of a short stream.
constexpr uint64_t kSmallThings = uint64_t{16} << 20;

struct Clocks {
  absl::Duration cpu = absl::ZeroDuration();
  absl::Duration wall = absl::ZeroDuration();
};

// The time this thread has spent on a processor, which leaves out waiting for
// a disk, and the time that has passed.
absl::StatusOr<Clocks> ReadClocks() {
  ASSIGN_OR_RETURN(struct timespec cpu,
                   bedrock::syscalls::clock_gettime(CLOCK_THREAD_CPUTIME_ID));
  ASSIGN_OR_RETURN(struct timespec wall,
                   bedrock::syscalls::clock_gettime(CLOCK_MONOTONIC));
  return Clocks{.cpu = absl::DurationFromTimespec(cpu),
                .wall = absl::DurationFromTimespec(wall)};
}

// The packed streams of a block, each read by the decoder and by the meters.
class PackedStreams {
 public:
  PackedStreams(const bedrock::FileDescriptor &file, const Block &block)
      : streams_(block.inputs.size()) {
    for (size_t i = 0; i < streams_.size(); ++i) {
      const CoderInput &input = block.inputs[i];
      if (input.coder.has_value()) continue;
      streams_[i] = std::make_unique<SharedStream>(
          file, input.offset, input.size,
          static_cast<size_t>(std::min<uint64_t>(
              kReadChunk, std::max<uint64_t>(input.size, 1))));
    }
  }

  std::unique_ptr<ByteSource> NewReader(size_t input) {
    return streams_[input]->NewReader();
  }
  SharedStream &stream(size_t input) { return *streams_[input]; }

  void UpdateHashes() {
    for (const std::unique_ptr<SharedStream> &stream : streams_) {
      if (stream != nullptr) stream->UpdateHash();
    }
  }
  absl::StatusOr<std::vector<std::string>> HashWhole() {
    std::vector<std::string> hashes;
    for (const std::unique_ptr<SharedStream> &stream : streams_) {
      if (stream == nullptr) continue;
      ASSIGN_OR_RETURN(std::string hash, stream->HashWhole());
      hashes.push_back(std::move(hash));
    }
    return hashes;
  }

 private:
  // Null for an input that is another coder's output.
  std::vector<std::unique_ptr<SharedStream>> streams_;
};

// How far back a coder's matches reach, nullopt if it has none that a meter can
// be told of.
absl::StatusOr<std::optional<uint64_t>> WindowOf(const Coder &coder) {
  if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
    return LzmaDictionarySize(*format, coder.props);
  }
  if (std::optional<DeflateFormat> format = DeflateFormatOf(coder)) {
    return DeflateWindow(*format);
  }
  return std::nullopt;
}

// Decodes one LZMA or Deflate stream of a block a second time, with meters.
class MeteredCoder {
 public:
  static uint64_t Memory(uint64_t window, size_t spacings, bool compress) {
    return window + spacings * (window / 8) +
           (compress ? KeptLimit(window) + NeededByteStore::FixedMemory() : 0);
  }

  static absl::StatusOr<std::unique_ptr<MeteredCoder>> Create(
      const Block &block, const Coder &coder, uint64_t farthest,
      std::span<const SpacingReport> spacings, bool compress,
      PackedStreams &packed) {
    uint64_t window = std::min(farthest, coder.unpacked_size);
    std::unique_ptr<MeteredCoder> metered(new MeteredCoder());
    if (compress) {
      ASSIGN_OR_RETURN(metered->store_,
                       NeededByteStore::Create(KeptLimit(window)));
    }
    for (const SpacingReport &spacing : spacings) {
      ASSIGN_OR_RETURN(
          CheckpointMeter meter,
          CheckpointMeter::Create(spacing.spacing, farthest,
                                  coder.unpacked_size, metered->store_.get()));
      metered->meters_.push_back(std::move(meter));
    }
    ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> input,
                     OpenInput(block, coder.inputs[0], [&](size_t index) {
                       const SharedStream &stream = packed.stream(index);
                       metered->reads_.emplace_back(&stream, stream.readers());
                       return packed.NewReader(index);
                     }));
    std::span<CheckpointMeter> meters = metered->meters_;
    if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
      ASSIGN_OR_RETURN(
          std::unique_ptr<LzmaSource> source,
          LzmaSource::Create(*format, coder.props, coder.unpacked_size,
                             std::move(input), meters));
      metered->lzma_ = source.get();
      metered->source_ = std::move(source);
    } else {
      metered->source_ = std::make_unique<DeflateSource>(
          *DeflateFormatOf(coder), coder.unpacked_size, std::move(input),
          meters);
    }
    return metered;
  }

  // Whether it can go on with what the decoder of the block has read.
  bool IsBehind() const {
    return !done_ && absl::c_all_of(reads_, [](const auto &read) {
      return read.first->IsAllRead() ||
             read.first->Waiting(read.second) >= kEnoughWaiting;
    });
  }
  bool done() const { return done_; }

  absl::Status Read(std::span<uint8_t> buffer) {
    ASSIGN_OR_RETURN(size_t count, source_->Read(buffer));
    if (count == 0) done_ = true;
    return absl::OkStatus();
  }

  void AddTo(BlockReport &report) {
    for (size_t i = 0; i < meters_.size(); ++i) {
      meters_[i].Finish();
      report.spacings[i].index += meters_[i].index_size();
    }
    if (lzma_ == nullptr) return;
    Lzma2Resets resets = lzma_->resets();
    report.resets.dictionary += resets.dictionary;
    report.resets.state += resets.state;
    report.resets.longest_run =
        std::max(report.resets.longest_run, resets.longest_run);
  }

 private:
  MeteredCoder() = default;

  static uint64_t KeptLimit(uint64_t window) {
    return std::min(2 * window, kMostKept);
  }

  std::unique_ptr<NeededByteStore> store_;
  std::vector<CheckpointMeter> meters_;
  // The streams that it reads, with the number of its reader of each.
  std::vector<std::pair<const SharedStream *, size_t>> reads_;
  std::unique_ptr<ByteSource> source_;
  // The same, if it is of LZMA.
  const LzmaSource *absl_nullable lzma_ = nullptr;
  bool done_ = false;
};

absl::Status CheckSize(uint64_t size, uint64_t expected) {
  if (size == expected) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat("The block unpacks to ", size,
                                          " bytes instead of ", expected));
}

// The memory that MeasureBlock takes.
absl::StatusOr<uint64_t> MemoryNeeded(const Block &block, size_t spacings,
                                      bool compress) {
  ASSIGN_OR_RETURN(uint64_t memory, DecoderMemory(block));
  memory += kSmallThings;
  if (spacings == 0) return memory;
  for (const Coder &coder : block.coders) {
    ASSIGN_OR_RETURN(std::optional<uint64_t> window, WindowOf(coder));
    if (window.has_value()) {
      memory += MeteredCoder::Memory(std::min(*window, coder.unpacked_size),
                                     spacings, compress);
    }
  }
  return memory;
}

// The time up to `position`, between the two steps around it in proportion.
absl::Duration TimeUpTo(std::span<const absl::Duration> time_up_to,
                        uint64_t step, uint64_t size, uint64_t position) {
  size_t index = position / step;
  if (index + 1 >= time_up_to.size()) return time_up_to.back();
  uint64_t begin = index * step;
  uint64_t length = std::min(step, size - begin);
  double part =
      static_cast<double>(position - begin) / static_cast<double>(length);
  return time_up_to[index] + (time_up_to[index + 1] - time_up_to[index]) * part;
}

}  // namespace

std::vector<absl::Duration> SegmentTimes(
    std::span<const absl::Duration> time_up_to, uint64_t step, uint64_t size,
    uint64_t spacing) {
  std::vector<absl::Duration> times;
  absl::Duration before = absl::ZeroDuration();
  for (uint64_t begin = 0; begin < size;) {
    uint64_t end = size - begin > spacing ? begin + spacing : size;
    absl::Duration now = TimeUpTo(time_up_to, step, size, end);
    times.push_back(now - before);
    before = now;
    begin = end;
  }
  return times;
}

absl::StatusOr<BlockReport> MeasureBlock(const bedrock::FileDescriptor &file,
                                         const Block &block,
                                         const MeasureOptions &options) {
  BlockReport report = {.resets = {},
                        .spacings = {},
                        .members = {},
                        .more_members = {},
                        .zlib = {},
                        .packed_hashes = {}};
  ASSIGN_OR_RETURN(report.decoder_memory, DecoderMemory(block));
  uint64_t size = block.unpacked_size();
  if (absl::c_any_of(block.coders, [](const Coder &coder) {
        return LzmaFormatOf(coder).has_value() ||
               DeflateFormatOf(coder).has_value();
      })) {
    for (uint64_t spacing : options.spacings) {
      if (size > spacing) {
        report.spacings.push_back({.spacing = spacing, .index = {}});
      }
    }
  }

  bool compress = true;
  ASSIGN_OR_RETURN(uint64_t memory,
                   MemoryNeeded(block, report.spacings.size(), compress));
  if (memory > options.memory->limit()) {
    compress = false;
    ASSIGN_OR_RETURN(memory,
                     MemoryNeeded(block, report.spacings.size(), compress));
  }
  ASSIGN_OR_RETURN(MemoryBudget::Share share, options.memory->Take(memory));

  // Before the sources that read them.
  PackedStreams packed(file, block);
  ASSIGN_OR_RETURN(
      std::unique_ptr<ByteSource> decoder,
      OpenBlock(block, [&](size_t index) { return packed.NewReader(index); }));
  std::vector<std::unique_ptr<MeteredCoder>> metered;
  if (!report.spacings.empty()) {
    for (const Coder &coder : block.coders) {
      ASSIGN_OR_RETURN(std::optional<uint64_t> window, WindowOf(coder));
      if (window.has_value()) {
        ASSIGN_OR_RETURN(
            std::unique_ptr<MeteredCoder> one,
            MeteredCoder::Create(block, coder, *window, report.spacings,
                                 compress, packed));
        metered.push_back(std::move(one));
      }
    }
  }

  std::unique_ptr<ZlibMatcher> matcher;
  if (block.coders.size() == 1 && block.coders[0].method == Method::kDeflate) {
    ASSIGN_OR_RETURN(matcher, ZlibMatcher::Create(
                                  packed.NewReader(block.coders[0].inputs[0]),
                                  kMostRecompressed));
  }

  // The meters go on whenever the file has been read further for the decoder,
  // so that little of it is kept, and after the decoder's end.
  MemberAllowance own_allowance = options.limits;
  MemberScanner scanner(
      block.members, options.spool,
      options.allowance == nullptr ? own_allowance : *options.allowance);
  // One byte more than a short block has, so that the end is seen at once.
  std::vector<uint8_t> buffer(
      static_cast<size_t>(std::min<uint64_t>(kStep - 1, size) + 1));
  std::vector<absl::Duration> time_up_to = {absl::ZeroDuration()};
  uint64_t unpacked = 0;
  bool decoded = false;
  while (true) {
    if (options.stop->IsSet()) {
      return absl::CancelledError("Stopped by a signal");
    }
    auto next = absl::c_find_if(metered, [&](const auto &coder) {
      return decoded ? !coder->done() : coder->IsBehind();
    });
    if (next != metered.end()) {
      RETURN_IF_ERROR((*next)->Read(
          std::span(buffer).first(std::min(buffer.size(), kMeteredStep))));
    } else if (!decoded) {
      ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
      ASSIGN_OR_RETURN(size_t count, ReadUpTo(*decoder, buffer));
      ASSIGN_OR_RETURN(Clocks end, ReadClocks());
      report.decode_cpu += end.cpu - begin.cpu;
      report.decode_wall += end.wall - begin.wall;
      unpacked += count;
      if (unpacked > size) return CheckSize(unpacked, size);
      if (count > 0) time_up_to.push_back(report.decode_cpu);
      decoded = count < buffer.size();
      RETURN_IF_ERROR(scanner.Update(std::span(buffer).first(count)));
      if (matcher != nullptr) {
        RETURN_IF_ERROR(matcher->Update(std::span(buffer).first(count)));
      }
    } else {
      break;
    }
    packed.UpdateHashes();
  }
  RETURN_IF_ERROR(CheckSize(unpacked, size));
  if (matcher != nullptr) {
    ASSIGN_OR_RETURN(report.zlib, matcher->Finish());
  }

  for (const std::unique_ptr<MeteredCoder> &coder : metered) {
    coder->AddTo(report);
  }
  for (SpacingReport &spacing : report.spacings) {
    std::vector<absl::Duration> times =
        SegmentTimes(time_up_to, kStep, size, spacing.spacing);
    absl::c_sort(times);
    spacing.typical_segment = times[times.size() / 2];
    spacing.worst_segment = times.back();
  }
  report.members = scanner.TakeReports();
  report.more_members = scanner.TakeMoreMembers();
  report.unopened_members = scanner.unopened();
  report.checked_bytes = scanner.checked_bytes();
  // The readers go first: what they left unread is then not kept.
  metered.clear();
  matcher.reset();
  decoder.reset();
  ASSIGN_OR_RETURN(report.packed_hashes, packed.HashWhole());
  return report;
}

absl::StatusOr<uint64_t> ParseSize(std::string_view text) {
  std::string_view number = text;
  uint64_t unit = 1;
  if (absl::ConsumeSuffix(&number, "KiB")) {
    unit = uint64_t{1} << 10;
  } else if (absl::ConsumeSuffix(&number, "MiB")) {
    unit = uint64_t{1} << 20;
  } else if (absl::ConsumeSuffix(&number, "GiB")) {
    unit = uint64_t{1} << 30;
  }
  uint64_t value = 0;
  if (!absl::SimpleAtoi(number, &value) || value == 0 ||
      value > std::numeric_limits<uint64_t>::max() / unit) {
    return bedrock::InvalidArgumentErrorBuilder()
           << "\"" << bedrock::EscapeBytes(text)
           << "\" is not a size such as 64MiB";
  }
  return value * unit;
}

}  // namespace refold
