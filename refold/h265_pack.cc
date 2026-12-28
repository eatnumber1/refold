// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h265_pack.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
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
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/h264_nal.h"
#include "refold/h264_syntax.h"
#include "refold/h265_fast_model.h"
#include "refold/h265_headers.h"
#include "refold/h265_model.h"
#include "refold/h265_slice.h"
#include "refold/h265_syntax.h"
#include "refold/mixing_coder.h"
#include "refold/shared_blocks.h"
#include "refold/slice_chunks.h"
#include "refold/slice_items.h"

namespace refold {
namespace {

constexpr std::array<uint32_t, 2> kSetTypes = {kH265SequenceSet,
                                               kH265PictureSet};
constexpr size_t kUnitHeader = H265UnitHeader::kSize;
constexpr size_t kMostHeader = H265PackWriter::kMostHeader;
// The most that the chunks keep in memory after they were made.
constexpr uint64_t kMostKept = uint64_t{32} << 20;
// No slice takes more than twice what it did, by far.
constexpr size_t kMostRecord = 2 * H265PackWriter::kMostChunk;
static_assert(H265PackWriter::kMostChunk == kMostH265Slice);
// To read a header and the sets takes as long as this many cells. More would
// have kMostCells refuse chunks that were stored.
constexpr uint64_t kCellsOfHeader = 1000;

}  // namespace

// Codes the slices of a chunk, both ways. What a slice's header leaves to those
// before it follows from those of the chunk.
class H265ChunkCoder : public SliceItems {
 public:
  ~H265ChunkCoder() override;

  const H265ParameterSets::Before &before() const { return before_; }
  // How long its slices take to read (H265PackOptions::usual_cells).
  uint64_t cells() const { return cells_; }

  // Whether the header's sizes of the parts of the data are those that these
  // have. The header has zeros in their place then.
  bool HasRightSizes(bool value) { return Bit(value, kHasRightSizes, {0}); }

  // The slice's elements, from one that writes or to one that reads. False if
  // they are no slice.
  bool Write(const H265UnitHeader &unit, const H265ParameterSets::Slice &slice,
             std::span<const uint8_t> data) {
    H264BitsIn bits(data);
    H265Syntax in(bits, kept_, slice.header);
    before_.Show(unit, slice);
    return Count(Walk(slice, in));
  }
  // Appends the data to `payload`, and says where its parts begin.
  std::optional<std::vector<size_t>> Read(const H265UnitHeader &unit,
                                          const H265ParameterSets::Slice &slice,
                                          std::vector<uint8_t> &payload) {
    H264BitsOut bits(payload);
    H265Syntax out(bits, kept_, slice.header);
    before_.Show(unit, slice);
    if (!Count(Walk(slice, out))) return std::nullopt;
    return out.parts();
  }

 protected:
  static constexpr uint32_t kEndOfKinds = SliceItems::kEndOfKinds + 1;

  // Walks over the elements of a slice, from `in` or to `out`, and says how
  // many cells that took; or nothing if they are no slice.
  virtual std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                                       H265Syntax<H264BitsIn> &in) = 0;
  virtual std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                                       H265Syntax<H264BitsOut> &out) = 0;

 private:
  static constexpr uint32_t kHasRightSizes = SliceItems::kEndOfKinds;

  uint32_t TypeOf(uint8_t first) const override { return first >> 1 & 31U; }
  bool Count(std::optional<uint64_t> cells) {
    cells_ += cells.value_or(0) + kCellsOfHeader;
    return cells.has_value();
  }

  H265KeptContexts kept_;
  H265ParameterSets::Before before_;
  uint64_t cells_ = 0;
};

H265ChunkCoder::~H265ChunkCoder() = default;

namespace {

template <class Model, class In, class Out>
std::optional<uint64_t> WalkWith(Model &model,
                                 const H265ParameterSets::Slice &slice, In &in,
                                 Out &out) {
  if (!model.Begin(slice) || !H265Walk(slice, model.picture(), in, out).Run()) {
    return std::nullopt;
  }
  return model.picture().TakeWork();
}

// The kinds of each model come before those of the items.
class SmallChunkCoder final : public H265ChunkCoder {
 public:
  // One that writes.
  SmallChunkCoder() : model_(coder_) {}
  explicit SmallChunkCoder(std::span<const uint8_t> record)
      : coder_(record), model_(coder_) {}

  std::vector<uint8_t> Finish() override { return coder_.Finish(); }

 private:
  static_assert(H265Model::kKinds + kEndOfKinds <= MixingCoder::kKinds);

  bool Code(bool bit, uint32_t kind,
            std::span<const uint32_t> contexts) override {
    return coder_.Bit(bit, H265Model::kKinds + kind, 0, contexts);
  }
  std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                               H265Syntax<H264BitsIn> &in) override {
    return WalkWith(model_, slice, in, model_);
  }
  std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                               H265Syntax<H264BitsOut> &out) override {
    return WalkWith(model_, slice, model_, out);
  }

  MixingCoder coder_;
  H265Model model_;
};

template <bool kReads>
class FastChunkCoder final : public H265ChunkCoder {
 public:
  FastChunkCoder()
    requires(!kReads)
      : contexts_(coder_, kKinds), model_(coder_, contexts_) {}
  explicit FastChunkCoder(std::span<const uint8_t> record)
    requires kReads
      : coder_(record), contexts_(coder_, kKinds), model_(coder_, contexts_) {}

  std::vector<uint8_t> Finish() override {
    // One that reads has nothing to end.
    if constexpr (kReads) return {};
    if constexpr (!kReads) return coder_.Finish();
  }

 private:
  static constexpr uint32_t kModelKinds = H265FastModel<kReads>::kKinds;
  static constexpr uint32_t kKinds = kModelKinds + kEndOfKinds;

  bool Code(bool bit, uint32_t kind,
            std::span<const uint32_t> contexts) override {
    typename FastContexts<FastCoder<kReads>>::Contexts all = {};
    std::ranges::copy(contexts, all.begin());
    return contexts_.Bit(bit, kModelKinds + kind, 0, all);
  }
  std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                               H265Syntax<H264BitsIn> &in) override {
    return WalkWith(model_, slice, in, model_);
  }
  std::optional<uint64_t> Walk(const H265ParameterSets::Slice &slice,
                               H265Syntax<H264BitsOut> &out) override {
    return WalkWith(model_, slice, model_, out);
  }

  FastCoder<kReads> coder_;
  FastContexts<FastCoder<kReads>> contexts_;
  H265FastModel<kReads> model_;
};

std::unique_ptr<H265ChunkCoder> WriterOf(H265Level level) {
  if (level == H265Level::kFast) {
    return std::make_unique<FastChunkCoder<false>>();
  }
  return std::make_unique<SmallChunkCoder>();
}

std::unique_ptr<H265ChunkCoder> ReaderOf(H265Level level,
                                         std::span<const uint8_t> record) {
  if (level == H265Level::kFast) {
    return std::make_unique<FastChunkCoder<true>>(record);
  }
  return std::make_unique<SmallChunkCoder>(record);
}

class H265Rebuilder : public ChunkRebuilder {
 public:
  H265Rebuilder(H265Level level, const ChunkTable &table,
                std::vector<H265ParameterSets> sets)
      : level_(level), table_(table), all_sets_(std::move(sets)) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    if (chunk.packed_size > H265PackWriter::kMostChunk ||
        chunk.contents_size > H265PackWriter::kMostChunk ||
        chunk.record_size > kMostRecord) {
      return DamagedSlices();
    }
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    std::vector<uint8_t> rest;
    rest.resize(chunk.contents_size);
    RETURN_IF_ERROR(table_.contents().ReadAt(chunk.contents_offset, rest));
    if (record.empty()) return rest;
    std::unique_ptr<H265ChunkCoder> coder =
        ReaderOf(level_, bedrock::BlobOf(record));
    return RebuildSliceChunk(
        chunk, rest, *coder,
        [&](std::vector<uint8_t> &packed) { return Slice(*coder, packed); });
  }

 private:
  absl::Status Slice(H265ChunkCoder &coder,
                     std::vector<uint8_t> &packed) const {
    ASSIGN_OR_RETURN(H265ParameterSets sets, ReadSetsOfSlice(all_sets_, coder));
    uint32_t length_bytes = coder.LengthBytes(0);
    if (length_bytes > kMostLengthBytes) return DamagedSlices();
    std::vector<uint8_t> header = coder.Header({}, kMostHeader);
    std::optional<H265UnitHeader> unit = ReadH265UnitHeader(header);
    if (!unit.has_value()) return DamagedSlices();
    std::vector<uint8_t> payload(header.begin() + kUnitHeader, header.end());
    std::optional<H265ParameterSets::Slice> slice =
        sets.ReadSlice(*unit, payload, coder.before());
    if (!slice.has_value() || slice->header.data != payload.size()) {
      return DamagedSlices();
    }
    bool has_right_sizes = coder.HasRightSizes(false);
    std::optional<std::vector<size_t>> parts =
        coder.Read(*unit, *slice, payload);
    if (!parts.has_value() || coder.cells() > H265PackWriter::kMostCells) {
      return DamagedSlices();
    }
    if (has_right_sizes) FillPartSizes(slice->header, *parts, payload);
    uint32_t zeros = coder.Zeros(0);
    if (zeros > kMostSliceZeros) return DamagedSlices();
    payload.resize(payload.size() + zeros);
    AppendUnit(std::span(header).first(kUnitHeader), payload, length_bytes,
               packed);
    return absl::OkStatus();
  }

  const H265Level level_;
  const ChunkTable &table_;
  const std::vector<H265ParameterSets> all_sets_;
};

class H265Packer : public Function {
 public:
  explicit H265Packer(H265Level level) : level_(level) {}

  std::string_view name() const override {
    return level_ == H265Level::kFast ? "h265-fast-pack" : "h265-pack";
  }
  uint32_t version() const override {
    return level_ == H265Level::kFast ? 1 : 2;
  }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return DamagedSlices();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    ASSIGN_OR_RETURN(
        std::vector<H265ParameterSets> sets,
        DecodeSliceSets<H265ParameterSets>(table->file_record(), kSetTypes));
    auto rebuilder =
        std::make_unique<H265Rebuilder>(level_, *table, std::move(sets));
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  const H265Level level_;
  mutable SharedBlocks kept_{kMostKept};
};

struct ParameterSet {
  uint32_t unit_type = 0;
  uint32_t id = 0;
  std::vector<uint8_t> payload;
};

std::optional<ParameterSet> ReadSet(std::span<const uint8_t> unit) {
  std::optional<H265UnitHeader> header = ReadH265UnitHeader(unit);
  if (!header.has_value() || header->layer != 0 ||
      std::ranges::find(kSetTypes, header->type) == kSetTypes.end() ||
      unit.size() > kMostSliceSet) {
    return std::nullopt;
  }
  std::optional<std::vector<uint8_t>> payload =
      UnescapeNal(unit.subspan(kUnitHeader));
  if (!payload.has_value()) return std::nullopt;
  std::optional<uint32_t> id = H265ParameterSets::IdOf(header->type, *payload);
  if (!id.has_value()) return std::nullopt;
  return ParameterSet{
      .unit_type = header->type, .id = *id, .payload = *std::move(payload)};
}

}  // namespace

bool H265Stream::Show(std::span<const uint8_t> unit) {
  std::optional<ParameterSet> set = ReadSet(unit);
  if (!set.has_value()) return false;
  sets_.Read(set->unit_type, set->payload);
  payloads_[{set->unit_type, set->id}] = std::move(set->payload);
  return true;
}

bool H265Stream::Has(std::span<const uint8_t> unit) const {
  std::optional<ParameterSet> set = ReadSet(unit);
  if (!set.has_value()) return false;
  auto place = payloads_.find({set->unit_type, set->id});
  return place != payloads_.end() && place->second == set->payload;
}

H265PackWriter::H265PackWriter(const H265PackOptions &options,
                               const bedrock::FileDescriptor &rest,
                               const bedrock::FileDescriptor &record)
    : options_(options),
      chunks_(std::min(4 * options.usual_chunk, kMostChunk), kMostRecord, rest,
              record) {}

H265PackWriter::~H265PackWriter() = default;

absl::Status H265PackWriter::Rest(std::span<const uint8_t> bytes) {
  return chunks_.Rest(bytes);
}

H265SliceBeginning H265PackWriter::Look(const H265Stream &stream,
                                        std::span<const uint8_t> begin,
                                        bool only_next) {
  std::optional<H265UnitHeader> unit = ReadH265UnitHeader(begin);
  if (!unit.has_value() || !unit->is_slice()) return {};
  // UnescapeNal does not take a unit that is cut anywhere.
  std::vector<uint8_t> payload;
  NalUnescaper unescaper;
  for (uint8_t byte : begin.subspan(kUnitHeader)) {
    NalUnescaper::Byte kind = unescaper.Step(byte);
    if (kind == NalUnescaper::Byte::kWrong) return {};
    if (kind == NalUnescaper::Byte::kPayload) payload.push_back(byte);
  }
  std::optional<H265ParameterSets::Slice> slice =
      stream.sets_.ReadSlice(*unit, payload, stream.before_);
  if (!slice.has_value()) return {};
  // More pictures than any encoder puts before those that are shown first.
  constexpr int32_t kFar = 32;
  if (only_next && !unit->is_idr() && stream.last_order_.has_value() &&
      std::abs(slice->header.order - *stream.last_order_) > kFar) {
    return {};
  }
  // It needs what was kept of the one before.
  if (slice->header.is_dependent) {
    return {.may_go_on = true, .read = payload.size()};
  }
  return LookAtH265Slice(*slice, payload, picture_);
}

absl::StatusOr<bool> H265PackWriter::Slice(H265Stream &stream,
                                           std::span<const uint8_t> unit,
                                           size_t length_bytes) {
  size_t size = unit.size() + length_bytes;
  if (size > kMostChunk || length_bytes > kMostLengthBytes ||
      (length_bytes != 0 && unit.size() >> (8 * length_bytes) != 0)) {
    return false;
  }
  std::optional<H265UnitHeader> header = ReadH265UnitHeader(unit);
  if (!header.has_value()) return false;
  std::optional<std::vector<uint8_t>> payload =
      UnescapeNal(unit.subspan(kUnitHeader));
  if (!payload.has_value()) return false;
  // What reads the chunk knows no more than this.
  auto read = [&]() {
    H265ChunkCoder *coder = chunks_.coder();
    return stream.sets_.ReadSlice(
        *header, *payload,
        coder == nullptr ? H265ParameterSets::Before() : coder->before());
  };
  std::optional<H265ParameterSets::Slice> slice = read();
  if (!slice.has_value()) return false;
  size_t data = slice->header.data;
  if (kUnitHeader + data > kMostHeader) return false;
  uint64_t cells = chunks_.coder() == nullptr ? 0 : chunks_.coder()->cells();
  bool is_large = chunks_.size() + size > kMostChunk;
  // Ends the chunk before a slice that does not depend on the one before it.
  // Later ones may depend on it, and are in the same chunk.
  auto end_chunk = [&]() -> absl::Status {
    RETURN_IF_ERROR(chunks_.End());
    cells = 0;
    slice = read();
    if (!slice.has_value()) {
      return absl::InternalError("A slice was read in two ways");
    }
    return absl::OkStatus();
  };
  // To check a slice takes long. So whatever can end a chunk before that does,
  // although the slice may turn out to be none.
  if (!slice->header.is_dependent &&
      (is_large || chunks_.size() >= 4 * options_.usual_chunk ||
       (slice->header.is_first && (chunks_.size() >= options_.usual_chunk ||
                                   cells >= options_.usual_cells)))) {
    RETURN_IF_ERROR(end_chunk());
    is_large = false;
  }
  // A slice cannot depend on one of another chunk.
  if (chunks_.coder() == nullptr) checker_.Forget();
  std::optional<H265SliceChecker::Found> found =
      checker_.Check(*slice, *payload);
  if (!found.has_value()) return false;
  // If more than zeros follows, this was not all of it, or no slice.
  std::span<const uint8_t> after = std::span(*payload).subspan(found->end);
  if (after.size() > kMostSliceZeros ||
      std::ranges::any_of(after, [](uint8_t byte) { return byte != 0; })) {
    checker_.Forget();
    return false;
  }

  is_large = is_large || (cells > 0 && cells + found->work + kCellsOfHeader >
                                           2 * options_.usual_cells);
  if (is_large) {
    checker_.Forget();
    if (slice->header.is_dependent) return false;
    RETURN_IF_ERROR(end_chunk());
    if (!checker_.Check(*slice, *payload).has_value()) {
      return absl::InternalError("A slice was read in two ways");
    }
  }
  uint32_t sequence_id = slice->parameters.sequence;
  std::optional<uint32_t> sequence = chunks_.files().NumberOf(
      kH265SequenceSet, stream.payloads_[{kH265SequenceSet, sequence_id}]);
  std::optional<uint32_t> picture = chunks_.files().NumberOf(
      kH265PictureSet,
      stream.payloads_[{kH265PictureSet, slice->header.picture_set}]);
  if (!sequence.has_value() || !picture.has_value()) {
    checker_.Forget();
    return false;
  }

  stream.before_.Show(*header, *slice);
  stream.last_order_ = slice->header.order;
  H265ChunkCoder &chunk =
      chunks_.BeginSlice([this] { return WriterOf(options_.level); });
  chunk.SequenceNumber(*sequence);
  chunk.PictureNumber(*picture);
  chunk.LengthBytes(static_cast<uint32_t>(length_bytes));
  std::vector<uint8_t> beginning(
      payload->begin(), payload->begin() + static_cast<ptrdiff_t>(data));
  if (found->has_right_sizes) ClearPartSizes(slice->header, beginning);
  beginning.insert(beginning.begin(), unit.begin(), unit.begin() + kUnitHeader);
  chunk.Header(beginning, kMostHeader);
  chunk.HasRightSizes(found->has_right_sizes);
  if (!chunk.Write(*header, *slice, std::span(*payload).subspan(data))) {
    return absl::InternalError("A slice was read in two ways");
  }
  chunk.Zeros(static_cast<uint32_t>(after.size()));
  chunks_.EndSlice(unit.first(kUnitHeader), *payload, length_bytes);
  return true;
}

absl::StatusOr<H265PackWriter::Written> H265PackWriter::Finish() {
  RETURN_IF_ERROR(chunks_.End());
  return chunks_.files().Finish();
}

std::unique_ptr<const Function> H265PackAt(H265Level level) {
  return std::make_unique<H265Packer>(level);
}

std::unique_ptr<const Function> H265PackFunction() {
  return H265PackAt(H265Level::kSmall);
}

std::unique_ptr<const Function> H265FastPackFunction() {
  return H265PackAt(H265Level::kFast);
}

}  // namespace refold
