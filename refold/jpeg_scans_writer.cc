// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_scans_writer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_headers.h"
#include "refold/jpeg_huffman.h"
#include "refold/jpeg_part_reader.h"
#include "refold/jpeg_part_scan.h"
#include "refold/jpeg_part_step.h"
#include "refold/jpeg_plain_scan.h"
#include "refold/jpeg_rest.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scans.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

constexpr uint8_t kBaselineFrame = 0xC0;
constexpr uint8_t kProgressiveFrame = 0xC2;
constexpr uint8_t kHuffmanTables = 0xC4;
constexpr uint8_t kQuantizers = 0xDB;
constexpr uint8_t kRestartInterval = 0xDD;

// All of the numbers of a picture are in memory, two bytes each: 256 MiB.
constexpr uint64_t kMostBlocks = uint64_t{1} << 21;
// How often a picture is read, each time with fewer of its scans. This waits
// for nothing.
constexpr int kMostReads = 3;
// Pictures have some ten.
constexpr size_t kMostScans = 256;
// No more scans are read when they had so many runs, of 8 bytes in memory each.
constexpr size_t kMostRuns = size_t{1} << 24;
// How many blocks the scans may go over, for each byte of the file up to there,
// and how many more. A scan of all blocks can have some 20 bytes. Those of
// usual pictures go over one block or two for each of their bytes.
constexpr uint64_t kMostVisits = 8;
constexpr uint64_t kFreeVisits = uint64_t{1} << 24;

std::string TextOf(std::span<const uint8_t> bytes) {
  return {bytes.begin(), bytes.end()};
}

std::string Segment(uint8_t marker, std::string_view payload) {
  size_t size = payload.size() + 2;
  std::string segment = {'\xFF', static_cast<char>(marker),
                         static_cast<char>(size >> 8),
                         static_cast<char>(size & 0xFF)};
  absl::StrAppend(&segment, payload);
  return segment;
}

// The segments of a picture up to some place, as far as a scan behind them may
// take them.
class Segments {
 public:
  // False if they are not known.
  bool Take(std::span<const uint8_t> segments) {
    while (!segments.empty()) {
      std::optional<JpegSegment> segment = ReadJpegSegment(segments);
      if (!segment.has_value() || !headers_.Take(*segment)) return false;
      std::string text = TextOf(segments.first(segment->size));
      if (segment->marker == kQuantizers) {
        absl::StrAppend(&quantizers_, text);
      } else if (segment->marker == kHuffmanTables) {
        TakeCodes(TextOf(segment->payload));
      } else if (segment->marker == kRestartInterval) {
        restart_ = text;
      } else if (segment->marker >= kBaselineFrame &&
                 segment->marker <= kProgressiveFrame) {
        frame_ = text;
      }
      scan_ = TextOf(segment->payload);
      segments = segments.subspan(segment->size);
    }
    return true;
  }

  const JpegHeaders &headers() const { return headers_; }

  // What the scan that `others` end with takes of these.
  std::string ForScanOf(const Segments &others) const {
    std::string all = absl::StrCat(frame_, restart_);
    const JpegPartScan &scan = others.headers_.scan();
    for (size_t i = 0; i < scan.components.size(); ++i) {
      auto codes = static_cast<uint8_t>(others.scan_[2 + 2 * i]);
      if (scan.first == 0 && scan.high == 0) AppendCode(codes >> 4, all);
      if (scan.last > 0) AppendCode(0x10 | (codes & 0xF), all);
    }
    return all;
  }
  // The segment that begins their scan.
  std::string BeginOfScan() const { return Segment(kJpegScanMarker, scan_); }

  // Those of one scan with all of the numbers. nullopt if there is something
  // that it can't have.
  std::optional<std::string> ForPlainScan() const {
    if (frame_.empty()) return std::nullopt;
    std::string frame = frame_;
    frame[1] = static_cast<char>(kBaselineFrame);
    // What the tables of codes are for: the first numbers, or the others.
    std::string first(1, '\x00');
    absl::StrAppend(&first, TextOf(kPlainFirstCounts),
                    TextOf(kPlainFirstSymbols));
    std::string other(1, '\x10');
    absl::StrAppend(&other, TextOf(kPlainOtherCounts),
                    TextOf(kPlainOtherSymbols));
    JpegLayout layout = headers_.Layout();
    size_t count = layout.components.size();
    std::string scan(1, static_cast<char>(count));
    for (size_t i = 0; i < count; ++i) {
      // Its name, behind the marker, the size and 6 bytes of the frame.
      scan.push_back(frame[4 + 6 + 3 * i]);
      scan.push_back('\0');
    }
    scan.append({'\0', static_cast<char>(kJpegBlock - 1), '\0'});
    // At each row.
    const std::string restart = {static_cast<char>(layout.mcus_across >> 8),
                                 static_cast<char>(layout.mcus_across & 0xFF)};
    std::string all = absl::StrCat(
        quantizers_, frame, Segment(kHuffmanTables, first + other),
        Segment(kRestartInterval, restart), Segment(kJpegScanMarker, scan));
    if (!ReadJpegHeaders(bedrock::BlobOf(all)).has_value()) return std::nullopt;
    return all;
  }

 private:
  // The headers have seen that it is right.
  void TakeCodes(std::string_view left) {
    while (!left.empty()) {
      size_t size = 1 + kMostJpegCodeBits;
      for (char count : left.substr(1, kMostJpegCodeBits)) {
        size += static_cast<uint8_t>(count);
      }
      codes_[static_cast<uint8_t>(left[0])] = left.substr(0, size);
      left.remove_prefix(size);
    }
  }
  void AppendCode(int id, std::string &all) const {
    auto code = codes_.find(static_cast<uint8_t>(id));
    if (code == codes_.end()) return;
    absl::StrAppend(&all, Segment(kHuffmanTables, code->second));
  }

  JpegHeaders headers_;
  std::string quantizers_;
  std::string frame_;
  std::string restart_;
  // By what they are for, and their place there.
  std::map<uint8_t, std::string> codes_;
  // What the last segment has.
  std::string scan_;
};

// Some rows of a scan.
struct Part {
  JpegPartState state;
  JpegRuns runs;
  uint64_t size = 0;
};

// A scan of the file.
struct Scan {
  JpegPartScan scan;
  // The segments before it that are the scan's own, those that it takes from
  // before them, and all that it takes.
  std::string own_headers;
  std::string earlier_headers;
  std::string all_headers;
  // Where it begins in the file.
  uint64_t begin = 0;
  JpegPartRead read;
  // One for each group of rows.
  std::vector<Part> parts;
};

// Rows that are in one chunk.
struct Group {
  uint32_t first_row = 0;
  uint32_t rows = 0;
  // Where their bytes are in the one scan.
  uint64_t begin = 0;
  uint64_t size = 0;

  // The last byte, with the zero that is behind one of ones, is in the record.
  uint64_t EndSize(std::span<const uint8_t> plain) const {
    return size > 1 && plain[begin + size - 2] == 0xFF ? 2 : 1;
  }
};

struct Picture {
  JpegLayout layout;
  std::vector<JpegMcuRow> rows;
  std::vector<Scan> scans;
};

// The runs of these that begin in the rows, where `rule` is theirs.
JpegRuns RunsOf(std::span<const JpegRun> runs, const JpegBlockRange &range,
                uint32_t most, const JpegRunRule &rule) {
  JpegRuns result = {.most = most, .last = 0, .others = {}};
  auto run = absl::c_lower_bound(
      runs, range.begin,
      [](const JpegRun &one, uint32_t block) { return one.block < block; });
  for (; run != runs.end() && run->block < range.end; ++run) {
    std::optional<uint32_t> length = rule.LengthAt(run->block);
    if (!length.has_value() && run->block + run->length > range.end) {
      result.last = run->length;
    } else if (length != run->length) {
      result.others.push_back(*run);
    }
  }
  return result;
}

class Writer {
 public:
  Writer(const JpegScansOptions &options, const Bytes &file,
         const bedrock::FileDescriptor &rest,
         const bedrock::FileDescriptor &record)
      : options_(options), file_(file), rest_(file, rest, record) {}

  absl::StatusOr<JpegScansFacts> Write() {
    while (MayVisit(looked_)) {
      ASSIGN_OR_RETURN(std::optional<std::vector<uint8_t>> headers,
                       FindJpegHeaders(file_, looked_, HasSeveralScans));
      if (!headers.has_value()) break;
      RETURN_IF_ERROR(WritePicture(*headers));
    }
    RETURN_IF_ERROR(rest_.Finish());
    return facts_;
  }

 private:
  static bool HasSeveralScans(std::span<const uint8_t> bytes) {
    Segments segments;
    if (!segments.Take(bytes) || !segments.headers().HasQuantizers()) {
      return false;
    }
    const JpegHeaders &headers = segments.headers();
    JpegLayout layout = headers.Layout();
    return (headers.is_progressive() ||
            headers.scan().components.size() < layout.components.size()) &&
           uint64_t{layout.mcus_across} * layout.mcu_rows *
                   layout.BlocksInMcu() <=
               kMostBlocks;
  }

  // Whether another scan may be read, where so much of the file was.
  bool MayVisit(uint64_t offset) const {
    return visits_ <= kMostVisits * offset + kFreeVisits;
  }

  // Its first headers were just looked at.
  absl::Status WritePicture(std::span<const uint8_t> headers) {
    // With the tables that the one scan has too, the rest repeats itself.
    size_t others = 0;
    for (size_t i = 0; i < headers.size();) {
      std::optional<JpegSegment> segment = ReadJpegSegment(headers.subspan(i));
      if (!segment.has_value()) return absl::InternalError("no headers");
      i += segment->size;
      if (segment->marker == kQuantizers) others = i;
    }
    uint64_t begin = looked_ - headers.size() + others;

    size_t most_scans = kMostScans;
    for (int i = 0; i < kMostReads && most_scans > 0; ++i) {
      ASSIGN_OR_RETURN(Picture picture, Read(headers, others, most_scans));
      if (picture.scans.empty() ||
          picture.scans.back().read.end - begin < options_.least_scan_bytes) {
        return absl::OkStatus();
      }
      Segments first;
      if (!first.Take(headers)) return absl::InternalError("no headers");
      std::optional<std::string> plain_headers = first.ForPlainScan();
      std::vector<Group> groups;
      std::optional<std::vector<uint8_t>> plain =
          PlainScan(picture.layout, picture.rows, groups);
      if (!plain_headers.has_value() || !plain.has_value()) {
        return absl::OkStatus();
      }
      ASSIGN_OR_RETURN(size_t right, FindParts(picture, groups));
      if (right < picture.scans.size()) {
        // Those before it may have other numbers without it.
        most_scans = right;
        continue;
      }
      return WriteChunks(picture, begin, *plain_headers, *plain, groups);
    }
    return absl::OkStatus();
  }

  // As many scans as there are, and not more than `most`. The headers of the
  // first are its own from `others` on.
  absl::StatusOr<Picture> Read(std::span<const uint8_t> first_headers,
                               size_t others, size_t most) {
    Segments before;
    if (!before.Take(first_headers.first(others))) {
      return absl::InternalError("no headers");
    }
    std::span<const uint8_t> own = first_headers.subspan(others);
    Segments segments = before;
    if (!segments.Take(own)) return absl::InternalError("no headers");
    Picture picture = {
        .layout = segments.headers().Layout(), .rows = {}, .scans = {}};
    // To make room for them is work too.
    uint64_t blocks = uint64_t{picture.layout.mcus_across} *
                      picture.layout.mcu_rows * picture.layout.BlocksInMcu();
    visits_ += blocks;
    picture.rows.assign(picture.layout.mcu_rows, JpegMcuRow(picture.layout));
    std::vector<uint8_t> next;
    uint64_t offset = looked_;
    size_t runs = 0;
    while (picture.scans.size() < most && runs < kMostRuns &&
           MayVisit(offset)) {
      visits_ += blocks;
      Scan scan = {.scan = segments.headers().scan(),
                   .own_headers = TextOf(own),
                   .earlier_headers = before.ForScanOf(segments),
                   .all_headers = absl::StrCat(segments.ForScanOf(segments),
                                               segments.BeginOfScan()),
                   .begin = offset,
                   .read = {},
                   .parts = {}};
      ASSIGN_OR_RETURN(std::optional<JpegPartRead> read,
                       ReadJpegPart(scan.scan, picture.layout,
                                    segments.headers().is_progressive(), file_,
                                    offset, picture.rows));
      if (!read.has_value()) {
        if (picture.scans.empty()) break;
        // What it has read of it is in the numbers.
        size_t good = picture.scans.size();
        picture = {};
        return Read(first_headers, others, good);
      }
      scan.read = *std::move(read);
      runs += scan.read.runs.size();
      offset = scan.read.end;
      picture.scans.push_back(std::move(scan));

      ASSIGN_OR_RETURN(next, ReadPart(file_, offset, kMostJpegHeaders));
      std::optional<size_t> size = JpegHeadersSize(next);
      if (!size.has_value()) break;
      own = std::span(next).first(*size);
      offset += *size;
      before = segments;
      if (!segments.Take(own)) break;
    }
    return picture;
  }

  // The bytes of the one scan, and which rows are in a chunk. nullopt if there
  // is a number for which there is no code.
  std::optional<std::vector<uint8_t>> PlainScan(
      const JpegLayout &layout, std::span<const JpegMcuRow> rows,
      std::vector<Group> &groups) const {
    JpegScan scan = PlainJpegScan(layout);
    // Each row begins anew, as if it were alone.
    scan.layout.mcu_rows = 1;
    uint64_t row_blocks = uint64_t{layout.mcus_across} * layout.BlocksInMcu();
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < layout.mcu_rows; ++i) {
      if (i != 0) {
        bytes.push_back(0xFF);
        bytes.push_back(static_cast<uint8_t>(kFirstJpegRestart + (i - 1) % 8));
      }
      if (groups.empty() ||
          options_.pack.IsFull(groups.back().size,
                               groups.back().rows * row_blocks)) {
        groups.push_back(
            {.first_row = i, .rows = 0, .begin = bytes.size(), .size = 0});
      }
      JpegScanState state;
      if (!WriteJpegRow(scan, 0, rows[i], state, bytes)) return std::nullopt;
      Group &group = groups.back();
      ++group.rows;
      group.size = bytes.size() - group.begin;
    }
    if (groups.size() > 1 &&
        options_.pack.IsShort(groups.back().size,
                              groups.back().rows * row_blocks)) {
      uint32_t more = groups.back().rows;
      groups.pop_back();
      groups.back().rows += more;
      groups.back().size = bytes.size() - groups.back().begin;
    }
    if (absl::c_any_of(groups, [&](const Group &group) {
          return group.size > kMostJpegScansChunk ||
                 group.rows * row_blocks > kMostJpegScansBlocks;
        })) {
      return std::nullopt;
    }
    return bytes;
  }

  // Finds how each scan is written again. Returns how many are written as they
  // were, up to the first that is not.
  absl::StatusOr<size_t> FindParts(Picture &picture,
                                   std::span<const Group> groups) const {
    for (size_t i = 0; i < picture.scans.size(); ++i) {
      Scan &scan = picture.scans[i];
      size_t exceptions = Choose(picture, groups, kMostJpegRun, scan);
      if (exceptions != 0) {
        // Some programs have shorter runs, or none.
        uint32_t most = 1;
        for (const JpegRun &run : scan.read.runs) {
          most = std::max(most, run.length);
        }
        if (Choose(picture, groups, most, scan) > exceptions) {
          Choose(picture, groups, kMostJpegRun, scan);
        }
      }
      ASSIGN_OR_RETURN(bool is_same, IsWrittenAgain(picture, groups, scan));
      if (!is_same) return i;
    }
    return picture.scans.size();
  }

  // Chooses how the runs of the scan are stored. Returns how many need an entry
  // of their own.
  static size_t Choose(const Picture &picture, std::span<const Group> groups,
                       uint32_t most, Scan &scan) {
    size_t exceptions = 0;
    scan.parts.clear();
    for (const Group &group : groups) {
      Part &part = scan.parts.emplace_back();
      JpegRunRule rule(scan.scan, picture.layout, RowsOf(picture, group), most);
      part.runs = RunsOf(
          scan.read.runs,
          BlocksOfRows(scan.scan, picture.layout, group.first_row, group.rows),
          most, rule);
      exceptions += part.runs.others.size();
    }
    return exceptions;
  }

  static JpegPartRows RowsOf(const Picture &picture, const Group &group) {
    return {
        .first_row = group.first_row,
        .rows = std::span(picture.rows).subspan(group.first_row, group.rows)};
  }

  // Finds the states and sizes of the parts of the scan, if it is written as it
  // was.
  absl::StatusOr<bool> IsWrittenAgain(const Picture &picture,
                                      std::span<const Group> groups,
                                      Scan &scan) const {
    JpegPartState state;
    state.numbers.fills_with_ones = scan.read.fills_with_ones;
    uint64_t offset = scan.begin;
    for (size_t i = 0; i < groups.size(); ++i) {
      Part &part = scan.parts[i];
      part.state = state;
      std::vector<uint8_t> packed;
      if (!WriteJpegPart(scan.scan, picture.layout, RowsOf(picture, groups[i]),
                         part.runs, state, packed)) {
        return false;
      }
      ASSIGN_OR_RETURN(std::vector<uint8_t> next,
                       ReadPart(file_, offset, packed.size()));
      if (next != packed ||
          packed.size() + scan.own_headers.size() > kMostJpegScansChunk) {
        return false;
      }
      part.size = packed.size();
      offset += packed.size();
    }
    return offset == scan.read.end;
  }

  // The picture ends where its last scan does, and begins at `begin`.
  absl::Status WriteChunks(const Picture &picture, uint64_t begin,
                           std::string_view plain_headers,
                           std::span<const uint8_t> plain,
                           std::span<const Group> groups) {
    RETURN_IF_ERROR(rest_.OthersUpTo(begin));
    RETURN_IF_ERROR(rest_.AddToRest(bedrock::BlobOf(plain_headers)));
    uint64_t plain_begin = rest_.rest_size();
    RETURN_IF_ERROR(rest_.AddToRest(plain));

    uint64_t offset = begin;
    // Those of one group are together in the file only if there is no other.
    // Then a chunk has as many scans as it can.
    std::string record;
    uint64_t size = 0;
    size_t scans = 0;
    Group group;
    auto end_chunk = [&]() -> absl::Status {
      if (size == 0) return absl::OkStatus();
      ASSIGN_OR_RETURN(std::vector<uint8_t> packed,
                       ReadPart(file_, offset, size));
      offset += size;
      size = 0;
      scans = 0;
      std::string full = std::exchange(record, {});
      if (full.size() + kJpegChunkCost >= packed.size()) {
        return rest_.Others(packed);
      }
      // A chunk that did not come out again would be of no use.
      std::span<const uint8_t> contents =
          plain.subspan(group.begin, group.size - group.EndSize(plain));
      absl::StatusOr<std::vector<uint8_t>> made =
          MakeJpegScans(TextOf(contents), full, packed.size());
      if (!made.ok() || *made != packed) {
        ++facts_.failed_chunks;
        return rest_.Others(packed);
      }
      return rest_.Add(plain_begin + group.begin, contents.size(), packed,
                       full);
    };
    for (const Scan &scan : picture.scans) {
      for (size_t i = 0; i < groups.size(); ++i) {
        const Part &part = scan.parts[i];
        uint64_t printed = i == 0 ? scan.own_headers.size() : 0;
        if (groups.size() > 1 || scans == kMostScansInChunk ||
            size + printed + part.size > kMostJpegScansChunk) {
          RETURN_IF_ERROR(end_chunk());
        }
        // All of its bytes are in the state of the next part.
        if (printed + part.size == 0) continue;
        if (scans == 0) {
          group = groups[i];
          AppendShortNumber(record, group.first_row);
          AppendShortNumber(record, group.rows);
          uint64_t end = group.EndSize(plain);
          AppendShortNumber(record, end);
          record += TextOf(plain.subspan(group.begin + group.size - end, end));
        }
        JpegScanRecord one = {
            .headers = HeadersOf(scan, /*is_first=*/scans == 0, printed != 0),
            .printed = printed,
            .state = part.state,
            .runs = part.runs};
        one.AppendTo(scan.scan, record);
        size += printed + part.size;
        ++scans;
      }
    }
    RETURN_IF_ERROR(end_chunk());
    ++facts_.pictures;
    facts_.scan_bytes += offset - begin;
    looked_ = offset;
    return absl::OkStatus();
  }

  // For the first scan of a chunk, or one behind another. Those that are in the
  // file come last.
  static std::string HeadersOf(const Scan &scan, bool is_first,
                               bool is_printed) {
    if (!is_first) return scan.own_headers;
    return is_printed ? scan.earlier_headers + scan.own_headers
                      : scan.all_headers;
  }

  const JpegScansOptions options_;
  const Bytes &file_;
  JpegRestWriter rest_;
  JpegScansFacts facts_;
  // Up to where headers were looked for in the file and pictures were read.
  uint64_t looked_ = 0;
  // How many blocks all scans went over.
  uint64_t visits_ = 0;
};

}  // namespace

absl::StatusOr<JpegScansFacts> WriteJpegScans(
    const JpegScansOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &rest,
    const bedrock::FileDescriptor &record) {
  return Writer(options, file, rest, record).Write();
}

}  // namespace refold
