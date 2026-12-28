// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_writer.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scan_reader.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

// How much of a file is looked at at once.
constexpr uint64_t kLook = uint64_t{1} << 20;
// The most that a chunk of other bytes has.
constexpr size_t kMostOther = size_t{1} << 20;
// About what the table has for a chunk, and the other chunk that it cuts in
// two. A chunk that saves no more is stored as it is.
constexpr size_t kChunkCost = 32;
// How many chunks are coded at once at most. Each takes up to some 100 MiB.
constexpr size_t kMostWorkers = 8;
// How many blocks may be read, for each byte of the file up to there, of scans
// that turn out to be none, and how many more.
constexpr uint64_t kMostWaste = 4;
constexpr uint64_t kFreeWaste = uint64_t{1} << 22;

// Some rows of a scan.
struct Part {
  JpegRows rows;
  std::vector<JpegMcuRow> blocks;
  std::vector<uint8_t> packed;
  std::string record;
};

// Whether a segment with this marker is one that a scan takes. What is before
// the first of them is left out of the headers, so that a small picture in
// there, as cameras write one, is found too.
bool IsForScan(uint8_t marker) {
  return marker == 0xDB || marker == 0xC4 || marker == 0xDD || marker == 0xC0 ||
         marker == 0xC1;
}

struct Headers {
  std::vector<uint8_t> bytes;
  JpegScan scan;
};

template <class Float>
std::vector<uint8_t> CodeRows(const JpegLayout &layout, Part &part) {
  JpegModel<Float> model(layout, part.rows.table_bits);
  for (JpegMcuRow &row : part.blocks) model.Code(row);
  return model.Finish();
}

// Whether a reader takes the part with so many bytes more.
bool FitsBehind(const Part &part, size_t size) {
  return part.packed.size() + size <= kMostJpegChunk;
}

void WriteRecord(const JpegLayout &layout, Part &part) {
  part.rows.rows = static_cast<uint32_t>(part.blocks.size());
  // Some 64 bytes of memory for each byte. More is no better.
  part.rows.table_bits = std::clamp(
      static_cast<uint32_t>(std::bit_width(part.packed.size())) - 1, 12U, 19U);
  part.rows.AppendTo(layout, part.record);
  std::vector<uint8_t> coded =
      (HasExactFloats() ? CodeRows<ExactFloat> : CodeRows<SoftFloat>)(layout,
                                                                      part);
  part.record.append(coded.begin(), coded.end());
  part.blocks.clear();
}

class Writer {
 public:
  Writer(const JpegPackOptions &options, const Bytes &file,
         const bedrock::FileDescriptor &rest,
         const bedrock::FileDescriptor &record)
      : options_(options), file_(file), rest_(rest), table_(record) {}

  absl::StatusOr<JpegPackFacts> Write() {
    while (true) {
      ASSIGN_OR_RETURN(std::optional<Headers> headers, FindHeaders());
      if (!headers.has_value()) break;
      RETURN_IF_ERROR(WriteScan(*headers));
    }
    RETURN_IF_ERROR(OthersUpTo(file_.size()));
    RETURN_IF_ERROR(EndOthers());
    RETURN_IF_ERROR(table_.Finish("").status());
    return facts_;
  }

 private:
  // The next ones, from `looked_` on.
  absl::StatusOr<std::optional<Headers>> FindHeaders() {
    if (wasted_ > kMostWaste * looked_ + kFreeWaste) return std::nullopt;
    while (looked_ < file_.size()) {
      // The end of it is looked at again, unless it is that of the file.
      ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                       ReadPart(file_, looked_, kLook + kMostJpegHeaders));
      std::span<const uint8_t> block = bytes;
      size_t end = std::min<size_t>(block.size(), kLook);
      for (size_t i = 0; i < end; ++i) {
        if (block[i] != 0xFF || i + 1 == block.size() ||
            !IsForScan(block[i + 1])) {
          continue;
        }
        std::optional<size_t> size = JpegHeadersSize(block.subspan(i));
        if (!size.has_value()) continue;
        std::optional<JpegScan> scan = ReadJpegHeaders(block.subspan(i, *size));
        if (!scan.has_value()) continue;
        std::span<const uint8_t> headers = block.subspan(i, *size);
        looked_ += i + *size;
        return Headers{.bytes = {headers.begin(), headers.end()},
                       .scan = *std::move(scan)};
      }
      looked_ += end;
    }
    return std::nullopt;
  }

  // Gives what is not given yet to the rest.
  absl::Status OthersUpTo(uint64_t end) {
    while (given_ < end) {
      ASSIGN_OR_RETURN(std::vector<uint8_t> bytes,
                       ReadPart(file_, given_, std::min(end - given_, kLook)));
      RETURN_IF_ERROR(Others(bytes));
      given_ += bytes.size();
    }
    return absl::OkStatus();
  }
  absl::Status Others(std::span<const uint8_t> bytes) {
    while (!bytes.empty()) {
      size_t size = std::min(bytes.size(), kMostOther - others_.size());
      others_.insert(others_.end(), bytes.begin(),
                     bytes.begin() + static_cast<ptrdiff_t>(size));
      bytes = bytes.subspan(size);
      if (others_.size() == kMostOther) RETURN_IF_ERROR(EndOthers());
    }
    return absl::OkStatus();
  }
  absl::Status EndOthers() {
    if (others_.empty()) return absl::OkStatus();
    RETURN_IF_ERROR(
        table_.Add(rest_.written(), others_.size(), others_, /*record=*/""));
    rest_.Add(others_);
    others_.clear();
    return rest_.Write();
  }

  // Takes as much of a scan as can be stored.
  absl::Status WriteScan(const Headers &headers) {
    RETURN_IF_ERROR(OthersUpTo(looked_));
    headers_place_ = {
        .offset = rest_.written() + others_.size() - headers.bytes.size(),
        .size = headers.bytes.size()};
    const JpegLayout &layout = headers.scan.layout;
    uint64_t row_blocks = uint64_t{layout.mcus_across} * layout.BlocksInMcu();
    uint64_t scan_bytes = facts_.scan_bytes;

    JpegScanReader reader(headers.scan, file_, looked_);
    JpegScanState state;
    std::optional<bool> fills_with_ones;
    std::vector<Part> parts;
    bool begins = true;
    for (uint32_t number = 0; number < layout.mcu_rows; ++number) {
      JpegMcuRow row(layout);
      ASSIGN_OR_RETURN(bool is_read, reader.ReadRow(row));
      if (!is_read) break;
      JpegScanState before = state;
      // As long as none is known, nothing was filled.
      if (!fills_with_ones.has_value()) {
        fills_with_ones = reader.fills_with_ones();
      }
      state.fills_with_ones = fills_with_ones.value_or(true);
      std::vector<uint8_t> packed;
      bool is_same = WriteJpegRow(headers.scan, number, row, state, packed);
      if (is_same) {
        ASSIGN_OR_RETURN(is_same, IsNext(packed));
      }
      if (!is_same) break;
      if (begins || !FitsBehind(parts.back(), packed.size())) {
        JpegRows &rows = parts.emplace_back().rows;
        rows.first_row = number;
        rows.state = before;
      }
      Part &part = parts.back();
      part.rows.state.fills_with_ones = state.fills_with_ones;
      looked_ += packed.size();
      absl::c_copy(packed, std::back_inserter(part.packed));
      part.blocks.push_back(std::move(row));
      begins = part.packed.size() >= options_.usual_chunk ||
               part.blocks.size() * row_blocks >= options_.usual_blocks;
      if (begins && parts.size() > kMostWorkers) {
        // The last one is kept, as only a short one may follow.
        RETURN_IF_ERROR(WriteParts(layout, parts, parts.size() - 1));
      }
    }
    if (parts.empty()) wasted_ += row_blocks;
    if (parts.size() > 1 &&
        parts.back().packed.size() < options_.usual_chunk / 3 &&
        parts.back().blocks.size() * row_blocks < options_.usual_blocks / 3 &&
        FitsBehind(parts[parts.size() - 2], parts.back().packed.size())) {
      Part last = std::move(parts.back());
      parts.pop_back();
      Part &before = parts.back();
      before.rows.state.fills_with_ones = last.rows.state.fills_with_ones;
      absl::c_move(last.blocks, std::back_inserter(before.blocks));
      absl::c_copy(last.packed, std::back_inserter(before.packed));
    }
    RETURN_IF_ERROR(WriteParts(layout, parts, parts.size()));
    if (facts_.scan_bytes != scan_bytes) ++facts_.pictures;
    return absl::OkStatus();
  }

  // Whether these are the bytes of the file from `looked_` on.
  absl::StatusOr<bool> IsNext(std::span<const uint8_t> bytes) const {
    ASSIGN_OR_RETURN(std::vector<uint8_t> next,
                     ReadPart(file_, looked_, bytes.size()));
    return absl::c_equal(next, bytes);
  }

  // Takes the first `count` parts, which come next in the file.
  absl::Status WriteParts(const JpegLayout &layout, std::vector<Part> &parts,
                          size_t count) {
    // Chunks have nothing to do with each other, and each takes long.
    size_t workers = std::clamp<size_t>(std::thread::hardware_concurrency(), 1,
                                        kMostWorkers);
    std::span<Part> left = std::span(parts).first(count);
    while (!left.empty()) {
      std::span<Part> now = left.first(std::min(workers, left.size()));
      left = left.subspan(now.size());
      std::vector<std::thread> threads;
      for (Part &part : now) {
        if (part.packed.size() > kMostJpegChunk) continue;
        threads.emplace_back([&layout, &part] { WriteRecord(layout, part); });
      }
      for (std::thread &thread : threads) thread.join();
      for (const Part &part : now) RETURN_IF_ERROR(WritePart(part));
    }
    parts.erase(parts.begin(), parts.begin() + static_cast<ptrdiff_t>(count));
    return absl::OkStatus();
  }

  absl::Status WritePart(const Part &part) {
    given_ += part.packed.size();
    // A single row may be too long.
    if (part.packed.size() > kMostJpegChunk ||
        part.record.size() + kChunkCost >= part.packed.size()) {
      return Others(part.packed);
    }
    facts_.scan_bytes += part.packed.size();
    facts_.record_bytes += part.record.size();
    RETURN_IF_ERROR(EndOthers());
    return table_.Add(headers_place_.offset, headers_place_.size, part.packed,
                      part.record);
  }

  const JpegPackOptions options_;
  const Bytes &file_;
  PartWriter rest_;
  ChunkTableWriter table_;
  JpegPackFacts facts_;
  // Up to where headers were looked for in the file and pictures were read, and
  // up to where it is in the rest or the record.
  uint64_t looked_ = 0;
  uint64_t given_ = 0;
  uint64_t wasted_ = 0;
  // What is not yet in the rest.
  std::vector<uint8_t> others_;
  // Where the headers of the scan are in the rest.
  struct Place {
    uint64_t offset = 0;
    uint64_t size = 0;
  };
  Place headers_place_;
};

}  // namespace

absl::StatusOr<JpegPackFacts> WriteJpegPack(
    const JpegPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &rest,
    const bedrock::FileDescriptor &record) {
  return Writer(options, file, rest, record).Write();
}

}  // namespace refold
