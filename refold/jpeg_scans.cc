// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scans.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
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
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_part_scan.h"
#include "refold/jpeg_part_step.h"
#include "refold/jpeg_plain_scan.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scan_reader.h"
#include "refold/shared_blocks.h"
#include "refold/stream_parts.h"
#include "refold/text_bytes.h"

namespace refold {
namespace {

// The most that the chunks keep in memory after they were made: a photo.
constexpr uint64_t kMostKept = uint64_t{32} << 20;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of the scans of JPEG pictures");
}

// What AppendTo wrote, without the headers.
std::optional<JpegScanRecord> TakeState(const JpegPartScan &scan,
                                        Decoder &record) {
  JpegScanRecord taken;
  JpegPartState &state = taken.state;
  uint64_t fills = record.ShortNumber();
  uint64_t count = record.ShortNumber();
  uint64_t bits = record.ShortNumber();
  for (const JpegPartScan::Component &component : scan.components) {
    uint64_t first = record.ShortNumber();
    if (first > 0xFFFF) return std::nullopt;
    state.numbers.firsts.at(component.index) = static_cast<int16_t>(first);
  }
  uint64_t run = record.ShortNumber();
  uint64_t most = record.ShortNumber();
  uint64_t last = record.ShortNumber();
  uint64_t others = record.ShortNumber();
  if (!record.ok || fills > 1 || count >= 8 || bits >> count != 0 ||
      run > kMostJpegRun || most == 0 || most > kMostJpegRun ||
      last > kMostJpegRun) {
    return std::nullopt;
  }
  state.numbers.fills_with_ones = fills == 1;
  state.numbers.left = {.bits = static_cast<uint32_t>(bits),
                        .count = static_cast<uint32_t>(count)};
  state.run = static_cast<uint32_t>(run);
  taken.runs.most = static_cast<uint32_t>(most);
  taken.runs.last = static_cast<uint32_t>(last);
  uint64_t block = 0;
  for (uint64_t i = 0; i < others; ++i) {
    uint64_t distance = record.ShortNumber();
    uint64_t length = record.ShortNumber();
    if (!record.ok || distance > UINT32_MAX - block || length > kMostJpegRun) {
      return std::nullopt;
    }
    block += distance;
    taken.runs.others.push_back({.block = static_cast<uint32_t>(block),
                                 .length = static_cast<uint32_t>(length)});
  }
  return taken;
}

// False if they are not known, or do not end with one that begins a scan.
bool TakeSegments(std::span<const uint8_t> segments, JpegHeaders &headers) {
  uint8_t last = 0;
  while (!segments.empty()) {
    std::optional<JpegSegment> segment = ReadJpegSegment(segments);
    if (!segment.has_value() || !headers.Take(*segment)) return false;
    last = segment->marker;
    segments = segments.subspan(segment->size);
  }
  return last == kJpegScanMarker;
}

// The rows that are in `contents`.
absl::StatusOr<std::vector<JpegMcuRow>> ReadRows(JpegLayout layout,
                                                 uint32_t count,
                                                 std::string contents) {
  layout.mcu_rows = count;
  JpegScan scan = PlainJpegScan(layout);
  TextBytes bytes(std::move(contents));
  JpegScanReader reader(scan, bytes, 0);
  std::vector<JpegMcuRow> rows;
  for (uint32_t i = 0; i < count; ++i) {
    ASSIGN_OR_RETURN(bool is_read, reader.ReadRow(rows.emplace_back(layout)));
    if (!is_read) return Damaged();
  }
  return rows;
}

// The rows of MCUs that a chunk has.
struct ScanRows {
  JpegLayout layout;
  uint32_t first_row = 0;
  uint32_t count = 0;

  uint64_t Mcus() const { return uint64_t{count} * layout.mcus_across; }
  uint64_t Blocks() const { return Mcus() * layout.BlocksInMcu(); }
};

// What a record says, one scan after another.
class ScansOfRecord {
 public:
  explicit ScansOfRecord(std::string_view record)
      : left_({.left = record}),
        first_row_(left_.ShortNumber()),
        count_(left_.ShortNumber()),
        end_(left_.Bytes(left_.ShortNumber())) {}

  // False if there is none after the last. What follows is of this one.
  absl::StatusOr<bool> Next() {
    if (scans_ > 0 && left_.left.empty()) return false;
    std::string_view segments = left_.Bytes(left_.ShortNumber());
    uint64_t printed = left_.ShortNumber();
    if (scans_ == kMostScansInChunk || !left_.ok || printed > segments.size() ||
        !TakeSegments(bedrock::BlobOf(segments), headers_)) {
      return Damaged();
    }
    if (scans_ == 0 && !TakeRows()) return Damaged();
    ++scans_;
    printed_ = segments.substr(segments.size() - printed);
    std::optional<JpegScanRecord> state = TakeState(headers_.scan(), left_);
    if (!state.has_value()) return Damaged();
    state_ = *std::move(state);
    return true;
  }

  // Of all scans, and the end of their bytes in the contents.
  const ScanRows &rows() const { return rows_; }
  std::string_view end() const { return end_; }

  const JpegPartScan &scan() const { return headers_.scan(); }
  std::string_view printed() const { return printed_; }
  JpegScanRecord &state() { return state_; }

 private:
  bool TakeRows() {
    rows_.layout = headers_.Layout();
    if (first_row_ >= rows_.layout.mcu_rows || count_ == 0 ||
        count_ > rows_.layout.mcu_rows - first_row_) {
      return false;
    }
    rows_.first_row = static_cast<uint32_t>(first_row_);
    rows_.count = static_cast<uint32_t>(count_);
    return rows_.Blocks() <= kMostJpegScansBlocks;
  }

  Decoder left_;
  uint64_t first_row_;
  uint64_t count_;
  std::string_view end_;
  JpegHeaders headers_;
  ScanRows rows_;
  size_t scans_ = 0;
  std::string_view printed_;
  JpegScanRecord state_;
};

class JpegScansRebuilder : public ChunkRebuilder {
 public:
  explicit JpegScansRebuilder(const ChunkTable &table) : table_(table) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    if (chunk.packed_size > kMostJpegScansChunk ||
        chunk.record_size > kMostJpegScansChunk ||
        chunk.contents_size > kMostJpegScansChunk) {
      return Damaged();
    }
    ASSIGN_OR_RETURN(std::vector<uint8_t> contents,
                     ReadPart(table_.contents(), chunk.contents_offset,
                              chunk.contents_size));
    if (chunk.record_size == 0) return contents;
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    return MakeJpegScans({contents.begin(), contents.end()}, record,
                         chunk.packed_size);
  }

 private:
  const ChunkTable &table_;
};

class JpegScansPacker : public Function {
 public:
  std::string_view name() const override { return "jpeg-scans"; }
  uint32_t version() const override { return 1; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    if (!table->file_record().empty()) return Damaged();
    auto rebuilder = std::make_unique<JpegScansRebuilder>(*table);
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  mutable SharedBlocks kept_{kMostKept};
};

}  // namespace

void JpegScanRecord::AppendTo(const JpegPartScan &scan,
                              std::string &record) const {
  AppendShortNumber(record, headers.size());
  record += headers;
  AppendShortNumber(record, printed);
  AppendShortNumber(record, state.numbers.fills_with_ones ? 1 : 0);
  AppendShortNumber(record, state.numbers.left.count);
  AppendShortNumber(record, state.numbers.left.bits);
  for (const JpegPartScan::Component &component : scan.components) {
    AppendShortNumber(record, static_cast<uint16_t>(
                                  state.numbers.firsts.at(component.index)));
  }
  AppendShortNumber(record, state.run);
  AppendShortNumber(record, runs.most);
  AppendShortNumber(record, runs.last);
  AppendShortNumber(record, runs.others.size());
  uint32_t block = 0;
  for (const JpegRun &run : runs.others) {
    AppendShortNumber(record, run.block - block);
    AppendShortNumber(record, run.length);
    block = run.block;
  }
}

absl::StatusOr<std::vector<uint8_t>> MakeJpegScans(std::string contents,
                                                   std::string_view record,
                                                   uint64_t packed_size) {
  ScansOfRecord scans(record);
  ASSIGN_OR_RETURN(bool is_there, scans.Next());
  contents += scans.end();
  const ScanRows &part = scans.rows();
  ASSIGN_OR_RETURN(std::vector<JpegMcuRow> rows,
                   ReadRows(part.layout, part.count, std::move(contents)));
  std::vector<uint8_t> packed;
  while (is_there) {
    absl::c_copy(scans.printed(), std::back_inserter(packed));
    if (!WriteJpegPart(scans.scan(), part.layout,
                       {.first_row = part.first_row, .rows = rows},
                       scans.state().runs, scans.state().state, packed) ||
        packed.size() > packed_size) {
      return Damaged();
    }
    ASSIGN_OR_RETURN(is_there, scans.Next());
  }
  return packed;
}

absl::StatusOr<JpegScansWork> WorkOfJpegScans(std::string_view record) {
  ScansOfRecord scans(record);
  JpegScansWork work;
  while (true) {
    ASSIGN_OR_RETURN(bool is_there, scans.Next());
    if (!is_there) return work;
    const ScanRows &part = scans.rows();
    const JpegPartScan &scan = scans.scan();
    uint64_t blocks = 0;
    for (const JpegPartScan::Component &one : scan.components) {
      const JpegComponent &component = part.layout.components[one.index];
      blocks += part.Mcus() * component.across * component.down;
    }
    work.blocks += blocks;
    work.numbers += blocks * (scan.last - scan.first + 1);
  }
}

std::unique_ptr<const Function> JpegScansFunction() {
  return std::make_unique<JpegScansPacker>();
}

}  // namespace refold
