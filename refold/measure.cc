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
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/checkpoint_meter.h"
#include "refold/lzma_source.h"
#include "refold/sdk.h"

namespace refold {
namespace {

constexpr size_t kBuffer = size_t{1} << 20;
constexpr double kMebibyte = 1 << 20;

// The time this thread has spent on a processor, so that waiting for a disk
// does not count as the cost of decoding.
absl::StatusOr<absl::Duration> CpuTime() {
  ASSIGN_OR_RETURN(struct timespec time,
                   bedrock::syscalls::clock_gettime(CLOCK_THREAD_CPUTIME_ID));
  return absl::DurationFromTimespec(time);
}

// Checks a block's output against the CRC-32 of each member, in order.
class MemberChecker {
 public:
  explicit MemberChecker(std::span<const Member> members) : members_(members) {}

  absl::Status Update(std::span<const uint8_t> data) {
    while (!data.empty() && !members_.empty()) {
      const Member &member = members_.front();
      size_t count = static_cast<size_t>(
          std::min<uint64_t>(data.size(), member.size - done_));
      crc_.Update(data.first(count));
      data = data.subspan(count);
      done_ += count;
      if (done_ < member.size) return absl::OkStatus();
      if (member.crc32.has_value()) {
        if (crc_.value() != *member.crc32) {
          return absl::DataLossError("Wrong CRC-32 of a file in the block");
        }
        checked_bytes_ += member.size;
      }
      members_ = members_.subspan(1);
      done_ = 0;
      crc_ = Crc32();
    }
    return absl::OkStatus();
  }

  uint64_t checked_bytes() const { return checked_bytes_; }

 private:
  std::span<const Member> members_;
  Crc32 crc_;
  uint64_t done_ = 0;
  uint64_t checked_bytes_ = 0;
};

// Reads `source` to its end, giving each piece to `checker`, and returns its
// length.
absl::StatusOr<uint64_t> Drain(ByteSource &source, MemberChecker &checker,
                               const bedrock::TerminationFlag &stop) {
  std::vector<uint8_t> buffer(kBuffer);
  uint64_t size = 0;
  while (true) {
    if (stop.IsSet()) return absl::CancelledError("Stopped by a signal");
    ASSIGN_OR_RETURN(size_t count, source.Read(buffer));
    if (count == 0) return size;
    RETURN_IF_ERROR(checker.Update(std::span(buffer).first(count)));
    size += count;
  }
}

absl::Status CheckSize(uint64_t size, uint64_t expected) {
  if (size == expected) return absl::OkStatus();
  return absl::DataLossError(absl::StrCat("The block unpacks to ", size,
                                          " bytes instead of ", expected));
}

// Adds the checkpoints of the block's coder `coder` to `report`.
absl::Status MeasureCoder(const bedrock::FileDescriptor &file,
                          const Block &block, const Coder &coder,
                          LzmaFormat format,
                          const bedrock::TerminationFlag &stop,
                          BlockReport &report) {
  ASSIGN_OR_RETURN(uint64_t dictionary,
                   LzmaDictionarySize(format, coder.props));
  std::vector<CheckpointMeter> meters;
  for (const SpacingReport &spacing : report.spacings) {
    ASSIGN_OR_RETURN(CheckpointMeter meter,
                     CheckpointMeter::Create(spacing.spacing, dictionary,
                                             coder.unpacked_size));
    meters.push_back(std::move(meter));
  }
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> packed,
                   OpenInput(file, block, coder.inputs[0]));
  ASSIGN_OR_RETURN(
      std::unique_ptr<LzmaSource> source,
      LzmaSource::Create(format, coder.props, coder.unpacked_size,
                         std::move(packed), absl::MakeSpan(meters)));
  MemberChecker unchecked({});
  RETURN_IF_ERROR(Drain(*source, unchecked, stop).status());
  for (size_t i = 0; i < meters.size(); ++i) {
    meters[i].Finish();
    report.spacings[i].index += meters[i].index_size();
  }
  Lzma2Resets resets = source->resets();
  report.resets.dictionary += resets.dictionary;
  report.resets.state += resets.state;
  report.resets.longest_run =
      std::max(report.resets.longest_run, resets.longest_run);
  return absl::OkStatus();
}

std::string JsonString(std::string_view bytes) {
  // Escaped once to printable ASCII, and its backslashes and quotes again for
  // JSON, so that a reader of the JSON gets bedrock's EscapeBytes form.
  return absl::StrCat("\"",
                      absl::StrReplaceAll(bedrock::EscapeBytes(bytes),
                                          {{"\\", "\\\\"}, {"\"", "\\\""}}),
                      "\"");
}

std::string SpacingJson(const SpacingReport &report) {
  const IndexSize &index = report.index;
  return absl::StrFormat(
      R"({"spacing":%d,"checkpoints":%d,"full_window_bytes":%d,)"
      R"("needed_bytes":%d,"ranges":%d,"range_table_bytes":%d,)"
      R"("state_bytes":%d,"index_bytes":%d})",
      report.spacing, index.checkpoints, index.full_window_bytes,
      index.needed_bytes, index.ranges, index.range_table_bytes,
      index.state_bytes, index.TotalBytes());
}

std::string Mebibytes(uint64_t bytes) {
  return absl::StrFormat("%.1f", static_cast<double>(bytes) / kMebibyte);
}

std::string Percent(uint64_t part, uint64_t whole) {
  if (whole == 0) return "-";
  return absl::StrFormat(
      "%.2f%%", 100 * static_cast<double>(part) / static_cast<double>(whole));
}

// A size as ParseSize reads it, in the largest unit that divides it.
std::string SizeText(uint64_t size) {
  constexpr uint64_t kKibi = 1024;
  if (size % (kKibi * kKibi) == 0) {
    return absl::StrCat(size / (kKibi * kKibi), " MiB");
  }
  if (size % kKibi == 0) return absl::StrCat(size / kKibi, " KiB");
  return absl::StrCat(size, " B");
}

template <typename... Cells>
std::string Row(const Cells &...cells) {
  return absl::StrCat("| ", absl::StrJoin({absl::StrCat(cells)...}, " | "),
                      " |\n");
}

}  // namespace

absl::StatusOr<BlockReport> MeasureBlock(const bedrock::FileDescriptor &file,
                                         const Block &block,
                                         std::span<const uint64_t> spacings,
                                         const bedrock::TerminationFlag &stop) {
  // Its decoders' memory is gone before the measurement takes its own.
  ASSIGN_OR_RETURN(BlockReport report, DecodeWhole(file, block, stop));
  RETURN_IF_ERROR(MeasureCheckpoints(file, block, spacings, stop, report));
  return report;
}

absl::StatusOr<BlockReport> DecodeWhole(const bedrock::FileDescriptor &file,
                                        const Block &block,
                                        const bedrock::TerminationFlag &stop) {
  BlockReport report = {.method = MethodNames(block),
                        .packed_size = block.packed_size,
                        .unpacked_size = block.unpacked_size(),
                        .resets = {},
                        .spacings = {}};
  ASSIGN_OR_RETURN(report.decoder_memory, DecoderMemory(block));

  ASSIGN_OR_RETURN(absl::Duration begin, CpuTime());
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source, OpenBlock(file, block));
  MemberChecker checker(block.members);
  ASSIGN_OR_RETURN(uint64_t size, Drain(*source, checker, stop));
  ASSIGN_OR_RETURN(absl::Duration end, CpuTime());
  RETURN_IF_ERROR(CheckSize(size, report.unpacked_size));
  report.decode_cpu = end - begin;
  report.checked_bytes = checker.checked_bytes();
  return report;
}

absl::Status MeasureCheckpoints(const bedrock::FileDescriptor &file,
                                const Block &block,
                                std::span<const uint64_t> spacings,
                                const bedrock::TerminationFlag &stop,
                                BlockReport &report) {
  if (absl::c_none_of(block.coders, [](const Coder &coder) {
        return LzmaFormatOf(coder).has_value();
      })) {
    return absl::OkStatus();
  }
  for (uint64_t spacing : spacings) {
    if (report.unpacked_size > spacing) {
      report.spacings.push_back({.spacing = spacing, .index = {}});
    }
  }
  if (report.spacings.empty()) return absl::OkStatus();
  for (const Coder &coder : block.coders) {
    if (std::optional<LzmaFormat> format = LzmaFormatOf(coder)) {
      RETURN_IF_ERROR(MeasureCoder(file, block, coder, *format, stop, report));
    }
  }
  return absl::OkStatus();
}

std::string BlockJson(std::string_view path, size_t block,
                      const BlockReport &report) {
  return absl::StrFormat(
      R"({"archive":%s,"block":%d,"method":%s,"packed":%d,"unpacked":%d,)"
      R"("checked":%d,"decoder_memory":%d,"decode_cpu_seconds":%.3f,)"
      R"("dictionary_resets":%d,"state_resets":%d,"longest_run":%d,)"
      R"("spacings":[%s]})",
      JsonString(path), block, JsonString(report.method), report.packed_size,
      report.unpacked_size, report.checked_bytes, report.decoder_memory,
      absl::ToDoubleSeconds(report.decode_cpu), report.resets.dictionary,
      report.resets.state, report.resets.longest_run,
      absl::StrJoin(report.spacings, ",",
                    [](std::string *out, const SpacingReport &spacing) {
                      out->append(SpacingJson(spacing));
                    }));
}

std::string FailureJson(std::string_view path, size_t block,
                        const absl::Status &status) {
  return absl::StrFormat(R"({"archive":%s,"block":%d,"error":%s})",
                         JsonString(path), block,
                         JsonString(status.ToString()));
}

std::string FailureJson(std::string_view path, const absl::Status &status) {
  return absl::StrFormat(R"({"archive":%s,"error":%s})", JsonString(path),
                         JsonString(status.ToString()));
}

Summary::Summary(std::vector<uint64_t> spacings) {
  for (uint64_t spacing : spacings) spacings_[spacing];
}

void Summary::AddFailure(const absl::Status &status) {
  // The code alone: a message may name a file.
  ++failures_[absl::StatusCodeToString(status.code())];
}

void Summary::AddFailure(const Block &block, const absl::Status &status) {
  ++failures_[absl::StrCat(absl::StatusCodeToString(status.code()), " (",
                           MethodNames(block), ")")];
}

void Summary::AddBlock(const BlockReport &report) {
  ++blocks_;
  unpacked_size_ += report.unpacked_size;
  checked_bytes_ += report.checked_bytes;
  MethodTotals &method = methods_[report.method];
  ++method.blocks;
  method.packed_size += report.packed_size;
  method.unpacked_size += report.unpacked_size;
  method.largest_block = std::max(method.largest_block, report.unpacked_size);
  method.largest_memory =
      std::max(method.largest_memory, report.decoder_memory);
  method.decode_cpu += report.decode_cpu;
  method.resets.dictionary += report.resets.dictionary;
  method.resets.state += report.resets.state;
  method.resets.longest_run =
      std::max(method.resets.longest_run, report.resets.longest_run);
  for (auto &[spacing, totals] : spacings_) {
    if (report.unpacked_size > spacing) continue;
    ++totals.short_blocks;
    totals.short_bytes += report.unpacked_size;
  }
  for (const SpacingReport &spacing : report.spacings) {
    SpacingTotals::Measured &measured =
        spacings_[spacing.spacing].by_method[report.method];
    ++measured.blocks;
    measured.unpacked_size += report.unpacked_size;
    measured.index += spacing.index;
  }
}

std::string Summary::Markdown() const {
  std::string out = absl::StrFormat(
      "# 7z checkpoint measurement\n\n"
      "%d archives, %d blocks measured, %s MiB unpacked, of which %s had\n"
      "a CRC-32 in the archive and matched it.\n",
      archives_, blocks_, Mebibytes(unpacked_size_),
      Percent(checked_bytes_, unpacked_size_));
  if (!failures_.empty()) {
    absl::StrAppend(&out, "\n## Not measured\n\n",
                    Row("reason", "archives or blocks"), "|---|---|\n");
    for (const auto &[reason, count] : failures_) {
      absl::StrAppend(&out, Row(reason, count));
    }
  }

  absl::StrAppend(
      &out,
      "\n## Decoding whole blocks\n\n"
      "Speed is unpacked MiB for each second of processor time.\n\n",
      Row("method", "blocks", "packed MiB", "unpacked MiB", "largest block MiB",
          "most decoder memory MiB", "CPU s", "MiB/s"),
      "|---|---|---|---|---|---|---|---|\n");
  for (const auto &[name, method] : methods_) {
    double seconds = absl::ToDoubleSeconds(method.decode_cpu);
    double speed =
        static_cast<double>(method.unpacked_size) / kMebibyte / seconds;
    absl::StrAppend(
        &out,
        Row(name, method.blocks, Mebibytes(method.packed_size),
            Mebibytes(method.unpacked_size), Mebibytes(method.largest_block),
            Mebibytes(method.largest_memory), absl::StrFormat("%.1f", seconds),
            seconds > 0 ? absl::StrFormat("%.0f", speed) : "-"));
  }

  absl::StrAppend(&out,
                  "\n## Blocks that need no index\n\n"
                  "Blocks no longer than the spacing, of every method.\n\n",
                  Row("checkpoint every", "blocks", "of blocks", "of bytes"),
                  "|---|---|---|---|\n");
  for (const auto &[spacing, totals] : spacings_) {
    absl::StrAppend(&out, Row(SizeText(spacing), totals.short_blocks,
                              Percent(totals.short_blocks, blocks_),
                              Percent(totals.short_bytes, unpacked_size_)));
  }

  absl::StrAppend(
      &out,
      "\n## Index size\n\n"
      "Of the LZMA and LZMA2 streams in blocks longer than the spacing. The\n"
      "index is the needed bytes, the table of their ranges and the decoder\n"
      "states, before any compression.\n\n",
      Row("checkpoint every", "method", "blocks", "checkpoints",
          "full windows MiB", "needed MiB", "ranges", "index MiB",
          "index of unpacked"),
      "|---|---|---|---|---|---|---|---|---|\n");
  for (const auto &[spacing, totals] : spacings_) {
    for (const auto &[name, measured] : totals.by_method) {
      const IndexSize &index = measured.index;
      absl::StrAppend(
          &out,
          Row(SizeText(spacing), name, measured.blocks, index.checkpoints,
              Mebibytes(index.full_window_bytes), Mebibytes(index.needed_bytes),
              index.ranges, Mebibytes(index.TotalBytes()),
              Percent(index.TotalBytes(), measured.unpacked_size)));
    }
  }

  absl::StrAppend(
      &out,
      "\n## LZMA2 resets\n\n"
      "Counted in the measured blocks, without the reset that begins each\n"
      "stream. A checkpoint at a dictionary reset stores nothing; one at a\n"
      "state reset stores no decoder state. The longest run is the most\n"
      "output with no dictionary reset in it.\n\n",
      Row("method", "dictionary resets", "state resets", "longest run MiB"),
      "|---|---|---|---|\n");
  for (const auto &[name, method] : methods_) {
    if (method.resets.longest_run == 0) continue;
    absl::StrAppend(&out,
                    Row(name, method.resets.dictionary, method.resets.state,
                        Mebibytes(method.resets.longest_run)));
  }
  return out;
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
