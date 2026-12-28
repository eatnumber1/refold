// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_pack.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_coder.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_quick_coder.h"
#include "refold/jpeg_quick_model.h"
#include "refold/jpeg_scan.h"
#include "refold/shared_blocks.h"
#include "refold/stream_parts.h"

namespace refold {
namespace {

// The most that the chunks keep in memory after they were made: a photo.
constexpr uint64_t kMostKept = uint64_t{32} << 20;

// No store has the versions before these, 2 and 3 (DESIGN.md).
constexpr uint32_t kSmallVersion = 4;
// The next one.
constexpr uint32_t kQuickVersion = 5;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of JPEG pictures");
}

template <class Model>
absl::StatusOr<std::vector<uint8_t>> MakeRows(const JpegScan &scan,
                                              const JpegRows &rows,
                                              std::span<const uint8_t> coded,
                                              uint64_t packed_size) {
  Model model(scan.layout, rows.table_bits, coded);
  JpegMcuRow row(scan.layout);
  JpegScanState state = rows.state;
  std::vector<uint8_t> packed;
  uint64_t numbers_left = rows.numbers;
  for (uint32_t i = 0; i < rows.rows; ++i) {
    if (!model.Code(row, numbers_left) ||
        !WriteJpegRow(scan, rows.first_row + i, row, state, packed) ||
        packed.size() > packed_size) {
      return Damaged();
    }
  }
  if (numbers_left != 0) return Damaged();
  return packed;
}

class JpegRebuilder : public ChunkRebuilder {
 public:
  JpegRebuilder(JpegLevel level, const ChunkTable &table)
      : level_(level), table_(table) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    uint64_t most = MostJpegChunk(level_);
    if (chunk.packed_size > most || chunk.record_size > most ||
        chunk.contents_size > most) {
      return Damaged();
    }
    ASSIGN_OR_RETURN(std::vector<uint8_t> contents,
                     ReadPart(table_.contents(), chunk.contents_offset,
                              chunk.contents_size));
    if (chunk.record_size == 0) return contents;

    std::optional<JpegScan> scan = ReadJpegHeaders(contents);
    if (!scan.has_value()) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    Decoder decoder = {.left = record};
    std::optional<JpegRows> rows =
        JpegRows::TakeFrom(level_, scan->layout, decoder);
    if (!rows.has_value()) return Damaged();
    auto make = [&]<class Exact, class Soft>() {
      return (HasExactFloats() ? MakeRows<Exact>
                               : MakeRows<Soft>)(*scan, *rows,
                                                 bedrock::BlobOf(decoder.left),
                                                 chunk.packed_size);
    };
    return level_ == JpegLevel::kSmall
               ? make.template
                 operator()<JpegModel<ExactFloat>, JpegModel<SoftFloat>>()
               : make.template operator()<JpegQuickModel<ExactFloat>,
                                          JpegQuickModel<SoftFloat>>();
  }

 private:
  JpegLevel level_;
  const ChunkTable &table_;
};

class JpegPacker : public Function {
 public:
  explicit JpegPacker(JpegLevel level) : level_(level) {}

  std::string_view name() const override { return "jpeg-pack"; }
  uint32_t version() const override {
    return level_ == JpegLevel::kSmall ? kSmallVersion : kQuickVersion;
  }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    if (!table->file_record().empty()) return Damaged();
    auto rebuilder = std::make_unique<JpegRebuilder>(level_, *table);
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  JpegLevel level_;
  mutable SharedBlocks kept_{kMostKept};
};

}  // namespace

void JpegRows::AppendTo(const JpegLayout &layout, std::string &record) const {
  AppendShortNumber(record, first_row);
  AppendShortNumber(record, rows);
  AppendShortNumber(record, numbers);
  AppendShortNumber(record, table_bits);
  AppendShortNumber(record, state.fills_with_ones ? 1 : 0);
  AppendShortNumber(record, state.left.count);
  AppendShortNumber(record, state.left.bits);
  for (size_t i = 0; i < layout.components.size(); ++i) {
    AppendShortNumber(record, static_cast<uint16_t>(state.firsts.at(i)));
  }
}

std::optional<JpegRows> JpegRows::TakeFrom(JpegLevel level,
                                           const JpegLayout &layout,
                                           Decoder &record) {
  bool is_small = level == JpegLevel::kSmall;
  uint32_t fewest_table_bits = is_small
                                   ? JpegCoder<ExactFloat>::kFewestTableBits
                                   : JpegQuickCoder::kFewestTableBits;
  uint32_t most_table_bits = is_small ? JpegCoder<ExactFloat>::kMostTableBits
                                      : JpegQuickCoder::kMostTableBits;
  JpegRows rows;
  uint64_t first_row = record.ShortNumber();
  uint64_t count = record.ShortNumber();
  uint64_t numbers = record.ShortNumber();
  uint64_t table_bits = record.ShortNumber();
  uint64_t fills = record.ShortNumber();
  uint64_t left_count = record.ShortNumber();
  uint64_t left_bits = record.ShortNumber();
  for (size_t i = 0; i < layout.components.size(); ++i) {
    uint64_t first = record.ShortNumber();
    if (first > 0xFFFF) return std::nullopt;
    rows.state.firsts.at(i) = static_cast<int16_t>(first);
  }
  uint64_t blocks = uint64_t{layout.mcus_across} * layout.BlocksInMcu();
  if (!record.ok || first_row >= layout.mcu_rows || count == 0 ||
      count > layout.mcu_rows - first_row ||
      count * blocks > kMostJpegChunkBlocks || numbers < count * blocks ||
      numbers > kMostJpegChunkNumbers || table_bits < fewest_table_bits ||
      table_bits > most_table_bits || fills > 1 || left_count >= 8 ||
      left_bits >> left_count != 0) {
    return std::nullopt;
  }
  rows.first_row = static_cast<uint32_t>(first_row);
  rows.rows = static_cast<uint32_t>(count);
  rows.numbers = numbers;
  rows.table_bits = static_cast<uint32_t>(table_bits);
  rows.state.fills_with_ones = fills == 1;
  rows.state.left = {.bits = static_cast<uint32_t>(left_bits),
                     .count = static_cast<uint32_t>(left_count)};
  return rows;
}

std::unique_ptr<const Function> JpegPackFunction() {
  return std::make_unique<JpegPacker>(JpegLevel::kSmall);
}
std::unique_ptr<const Function> QuickJpegPackFunction() {
  return std::make_unique<JpegPacker>(JpegLevel::kQuick);
}
std::unique_ptr<const Function> JpegPackFunctionOf(JpegLevel level) {
  return level == JpegLevel::kSmall ? JpegPackFunction()
                                    : QuickJpegPackFunction();
}

}  // namespace refold
