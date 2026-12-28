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
#include "refold/core/bytes.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_quick_coder.h"
#include "refold/jpeg_quick_model.h"
#include "refold/jpeg_rest.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scan_reader.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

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

template <class Model>
std::vector<uint8_t> CodeRows(const JpegLayout &layout, Part &part) {
  Model model(layout, part.rows.table_bits);
  for (JpegMcuRow &row : part.blocks) model.Code(row);
  return model.Finish();
}

// Whether a reader takes the part with so many bytes more.
bool FitsBehind(const Part &part, size_t size) {
  return part.packed.size() + size <= kMostJpegChunk;
}

void WriteRecord(JpegLevel level, const JpegLayout &layout, Part &part) {
  part.rows.rows = static_cast<uint32_t>(part.blocks.size());
  // Some 64 bytes of memory for each byte with the small one, and some 4 with
  // the quick one. More is no better.
  auto size_bits = static_cast<uint32_t>(std::bit_width(part.packed.size()));
  part.rows.table_bits = level == JpegLevel::kSmall
                             ? std::clamp(size_bits - 1, 12U, 19U)
                             : std::clamp(std::max(size_bits, 5U) - 5,
                                          JpegQuickCoder::kFewestTableBits,
                                          JpegQuickCoder::kMostTableBits);
  part.rows.AppendTo(layout, part.record);
  std::vector<uint8_t> coded =
      level == JpegLevel::kSmall
          ? (HasExactFloats() ? CodeRows<JpegModel<ExactFloat>>
                              : CodeRows<JpegModel<SoftFloat>>)(layout, part)
          : (HasExactFloats()
                 ? CodeRows<JpegQuickModel<ExactFloat>>
                 : CodeRows<JpegQuickModel<SoftFloat>>)(layout, part);
  part.record.append(coded.begin(), coded.end());
  part.blocks.clear();
}

class Writer {
 public:
  Writer(const JpegPackOptions &options, const Bytes &file,
         const bedrock::FileDescriptor &rest,
         const bedrock::FileDescriptor &record)
      : options_(options), file_(file), rest_(file, rest, record) {}

  absl::StatusOr<JpegPackFacts> Write() {
    while (wasted_ <= kMostWaste * looked_ + kFreeWaste) {
      std::optional<JpegScan> scan;
      ASSIGN_OR_RETURN(
          std::optional<std::vector<uint8_t>> headers,
          FindJpegHeaders(file_, looked_, [&](std::span<const uint8_t> found) {
            scan = ReadJpegHeaders(found);
            return scan.has_value();
          }));
      if (!headers.has_value() || !scan.has_value()) break;
      RETURN_IF_ERROR(WriteScan(*scan, headers->size()));
    }
    RETURN_IF_ERROR(rest_.Finish());
    return facts_;
  }

 private:
  // Takes as much of a scan as can be stored. Its headers were just looked at.
  absl::Status WriteScan(const JpegScan &scan, size_t headers_size) {
    RETURN_IF_ERROR(rest_.OthersUpTo(looked_));
    headers_place_ = {.offset = rest_.rest_size() - headers_size,
                      .size = headers_size};
    const JpegLayout &layout = scan.layout;
    uint64_t row_blocks = uint64_t{layout.mcus_across} * layout.BlocksInMcu();
    uint64_t scan_bytes = facts_.scan_bytes;

    JpegScanReader reader(scan, file_, looked_);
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
      bool is_same = WriteJpegRow(scan, number, row, state, packed);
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
      begins =
          options_.IsFull(part.packed.size(), part.blocks.size() * row_blocks);
      if (begins && parts.size() > kMostWorkers) {
        // The last one is kept, as only a short one may follow.
        RETURN_IF_ERROR(WriteParts(layout, parts, parts.size() - 1));
      }
    }
    if (parts.empty()) wasted_ += row_blocks;
    if (parts.size() > 1 &&
        options_.IsShort(parts.back().packed.size(),
                         parts.back().blocks.size() * row_blocks) &&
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
        threads.emplace_back([this, &layout, &part] {
          WriteRecord(options_.level, layout, part);
        });
      }
      for (std::thread &thread : threads) thread.join();
      for (const Part &part : now) RETURN_IF_ERROR(WritePart(part));
    }
    parts.erase(parts.begin(), parts.begin() + static_cast<ptrdiff_t>(count));
    return absl::OkStatus();
  }

  absl::Status WritePart(const Part &part) {
    // A single row may be too long.
    if (part.packed.size() > kMostJpegChunk ||
        part.record.size() + kJpegChunkCost >= part.packed.size()) {
      return rest_.Others(part.packed);
    }
    facts_.scan_bytes += part.packed.size();
    facts_.record_bytes += part.record.size();
    return rest_.Add(headers_place_.offset, headers_place_.size, part.packed,
                     part.record);
  }

  const JpegPackOptions options_;
  const Bytes &file_;
  JpegRestWriter rest_;
  JpegPackFacts facts_;
  // Up to where headers were looked for in the file and pictures were read.
  uint64_t looked_ = 0;
  uint64_t wasted_ = 0;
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
