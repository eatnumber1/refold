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
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/exact_float.h"
#include "refold/in_order.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_quick_coder.h"
#include "refold/jpeg_quick_model.h"
#include "refold/jpeg_rest.h"
#include "refold/jpeg_scan.h"
#include "refold/jpeg_scan_reader.h"
#include "refold/stream_parts.h"
#include "ringwork/co.h"

namespace refold {
namespace {

// About the most memory that a chunk takes while it is coded.
constexpr uint64_t kChunkMemory = uint64_t{100} << 20;
// How many blocks may be read, for each byte of the file up to there, of scans
// that turn out to be none, and how many more.
constexpr uint64_t kMostWaste = 4;
constexpr uint64_t kFreeWaste = uint64_t{1} << 22;

// What is no picture has to fit into a chunk, too.
static_assert(kMostJpegOther <= MostJpegChunk(JpegLevel::kSmall));

// How much there is of what a reader takes only so much of.
struct Load {
  uint64_t bytes = 0;
  uint64_t blocks = 0;
  uint64_t numbers = 0;

  void Add(const Load &other) {
    bytes += other.bytes;
    blocks += other.blocks;
    numbers += other.numbers;
  }
};

// Whether a reader takes both together.
bool Fit(JpegLevel level, const Load &one, const Load &other = {}) {
  return one.bytes + other.bytes <= MostJpegChunk(level) &&
         one.blocks + other.blocks <= kMostJpegChunkBlocks &&
         one.numbers + other.numbers <= kMostJpegChunkNumbers;
}

// Some rows of a scan.
struct Part {
  JpegRows rows;
  Load load;
  std::vector<JpegMcuRow> blocks;
  std::vector<uint8_t> packed;
  std::string record;
};

template <class Model>
std::vector<uint8_t> CodeRows(const JpegLayout &layout, Part &part) {
  Model model(layout, part.rows.table_bits);
  uint64_t numbers_left = part.rows.numbers;
  for (JpegMcuRow &row : part.blocks) model.Code(row, numbers_left);
  return model.Finish();
}

void WriteRecord(JpegLevel level, const JpegLayout &layout, Part &part) {
  part.rows.rows = static_cast<uint32_t>(part.blocks.size());
  part.rows.numbers = part.load.numbers;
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
  Writer(Computing &computing, const JpegPackOptions &options,
         const Bytes &file, const bedrock::FileDescriptor &rest,
         const bedrock::FileDescriptor &record)
      : computing_(computing),
        options_(options),
        file_(file),
        rest_(file, rest, record) {}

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
      Load load = {.bytes = packed.size(),
                   .blocks = row_blocks,
                   .numbers = row.Numbers()};
      if (begins || !Fit(options_.level, parts.back().load, load)) {
        JpegRows &rows = parts.emplace_back().rows;
        rows.first_row = number;
        rows.state = before;
      }
      Part &part = parts.back();
      part.rows.state.fills_with_ones = state.fills_with_ones;
      part.load.Add(load);
      looked_ += packed.size();
      absl::c_copy(packed, std::back_inserter(part.packed));
      part.blocks.push_back(std::move(row));
      begins = options_.IsFull(part.load.bytes, part.load.blocks);
      if (begins && parts.size() > computing_.PartsAtOnce(kChunkMemory)) {
        // The last one is kept, as only a short one may follow.
        RETURN_IF_ERROR(WriteParts(layout, parts, parts.size() - 1));
      }
    }
    if (parts.empty()) wasted_ += row_blocks;
    if (parts.size() > 1 &&
        options_.IsShort(parts.back().load.bytes, parts.back().load.blocks) &&
        Fit(options_.level, parts[parts.size() - 2].load, parts.back().load)) {
      Part last = std::move(parts.back());
      parts.pop_back();
      Part &before = parts.back();
      before.rows.state.fills_with_ones = last.rows.state.fills_with_ones;
      before.load.Add(last.load);
      absl::c_move(last.blocks, std::back_inserter(before.blocks));
      absl::c_copy(last.packed, std::back_inserter(before.packed));
    }
    RETURN_IF_ERROR(WriteParts(layout, parts, parts.size()));
    if (facts_.scan_bytes != scan_bytes) ++facts_.pictures;
    return absl::OkStatus();
  }

  using ScanPart = Part;

  // For PackInOrder. Chunks have nothing to do with each other.
  class JpegPartPacker {
   public:
    using Part = ScanPart *absl_nonnull;

    JpegPartPacker(Writer &writer, const JpegLayout &layout,
                   std::span<ScanPart> parts)
        : writer_(writer), layout_(layout), left_(parts) {}

    absl::StatusOr<std::optional<Part>> Read() {
      if (left_.empty()) return std::nullopt;
      Part next = &left_.front();
      left_ = left_.subspan(1);
      return next;
    }
    co::Co<absl::Status> Pack(Part part) {
      if (!Fit(writer_.options_.level, part->load)) co_return absl::OkStatus();
      co_return co_await writer_.computing_.Pack(kChunkMemory, [&] {
        WriteRecord(writer_.options_.level, layout_, *part);
      });
    }
    absl::Status Write(Part part) { return writer_.WritePart(*part); }

   private:
    Writer &writer_;
    const JpegLayout &layout_;
    std::span<ScanPart> left_;
  };

  // Whether these are the bytes of the file from `looked_` on.
  absl::StatusOr<bool> IsNext(std::span<const uint8_t> bytes) const {
    ASSIGN_OR_RETURN(std::vector<uint8_t> next,
                     ReadPart(file_, looked_, bytes.size()));
    return absl::c_equal(next, bytes);
  }

  // Takes the first `count` parts, which come next in the file.
  absl::Status WriteParts(const JpegLayout &layout, std::vector<Part> &parts,
                          size_t count) {
    if (count == 0) return absl::OkStatus();
    JpegPartPacker packer(*this, layout, std::span(parts).first(count));
    RETURN_IF_ERROR(
        PackInOrder(computing_, computing_.PartsAtOnce(kChunkMemory), packer));
    parts.erase(parts.begin(), parts.begin() + static_cast<ptrdiff_t>(count));
    return absl::OkStatus();
  }

  absl::Status WritePart(const Part &part) {
    // A single row may be too much.
    if (!Fit(options_.level, part.load) ||
        part.record.size() + kJpegChunkCost >= part.packed.size()) {
      return rest_.Others(part.packed);
    }
    facts_.scan_bytes += part.packed.size();
    facts_.record_bytes += part.record.size();
    return rest_.Add(headers_place_.offset, headers_place_.size, part.packed,
                     part.record);
  }

  Computing &computing_;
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
    Computing &computing, const JpegPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &rest,
    const bedrock::FileDescriptor &record) {
  return Writer(computing, options, file, rest, record).Write();
}

}  // namespace refold
