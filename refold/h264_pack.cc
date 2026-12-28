// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_pack.h"

#include <algorithm>
#include <array>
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

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/h264_deep_model.h"
#include "refold/h264_fast_model.h"
#include "refold/h264_headers.h"
#include "refold/h264_history.h"
#include "refold/h264_model.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_slice_data.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder.h"
#include "refold/shared_blocks.h"
#include "refold/slice_chunks.h"
#include "refold/slice_items.h"

namespace refold {
namespace {

constexpr uint32_t kSequenceSet = 7;
constexpr uint32_t kPictureSet = 8;
constexpr std::array<uint32_t, 2> kSetTypes = {kSequenceSet, kPictureSet};
constexpr size_t kMostHeader = H264PackWriter::kMostHeader;
// The most that the chunks keep in memory after they were made.
constexpr uint64_t kMostKept = uint64_t{32} << 20;

// The slice that a unit is, of which `header` are the first bytes of the
// payload, up to its data at least. nullopt if it cannot be stored.
std::optional<H264ParameterSets::Slice> ReadSlice(
    const H264ParameterSets &sets, uint8_t unit_header,
    std::span<const uint8_t> header, bool is_deep) {
  std::optional<H264ParameterSets::Slice> slice =
      sets.ReadSlice(unit_header & 31U, unit_header >> 5 & 3U, header);
  if (!slice.has_value() || !CanWalkH264Slice(*slice) ||
      !H264History::Knows(slice->sequence) ||
      (is_deep && !H264DeepModel<ExactFloat>::Knows(*slice))) {
    return std::nullopt;
  }
  if (H264HeaderSize(slice->header) > header.size()) return std::nullopt;
  return slice;
}

}  // namespace

// Codes the slices of a chunk, both ways.
class H264ChunkCoder : public SliceItems {
 public:
  ~H264ChunkCoder() override;

  // The elements of a slice, from its payload, or to one that has the header.
  // Read gives false if they are no slice.
  virtual H264SliceRead Write(const H264ParameterSets::Slice &slice,
                              std::span<const uint8_t> payload) = 0;
  virtual bool Read(const H264ParameterSets::Slice &slice,
                    std::vector<uint8_t> &payload) = 0;
  // How many were written or read. 0 for the deep archive, which has no limit
  // of them.
  virtual uint64_t macroblocks() const = 0;

 private:
  uint32_t TypeOf(uint8_t first) const override { return first & 31U; }
};

H264ChunkCoder::~H264ChunkCoder() = default;

namespace {

// Of H264Level::kFast.
template <class Coder>
class FastChunkCoder : public H264ChunkCoder {
 public:
  FastChunkCoder() = default;
  explicit FastChunkCoder(std::span<const uint8_t> record) : coder_(record) {}

  std::vector<uint8_t> Finish() override {
    if constexpr (Coder::reads()) {
      return {};
    } else {
      return coder_.Finish();
    }
  }
  H264SliceRead Write(const H264ParameterSets::Slice &slice,
                      std::span<const uint8_t> payload) override {
    model_.Begin(slice);
    return ReadH264Slice(slice, payload, model_);
  }
  uint64_t macroblocks() const override { return model_.macroblocks(); }
  bool Read(const H264ParameterSets::Slice &slice,
            std::vector<uint8_t> &payload) override {
    model_.Begin(slice);
    return WriteH264Slice(slice, model_, payload);
  }

 private:
  using Model = H264FastModel<Coder>;

  // The kinds of the model come before those of the items.
  bool Code(bool bit, uint32_t kind,
            std::span<const uint32_t> contexts) override {
    std::array<uint32_t, 3> all = {};
    std::ranges::copy(contexts, all.begin());
    return rare_.Bit(bit, Model::kKinds + kind, 0, all);
  }

  Coder coder_;
  FastContexts<Coder> rare_{coder_, Model::kKinds + SliceItems::kEndOfKinds};
  Model model_{coder_, rare_};
};

// With a coder, and a model of H.264 that writes to it.
template <class Coder, class Model>
class ModelChunkCoder : public H264ChunkCoder {
 public:
  // `arguments` are those of the coder.
  template <class... Arguments>
  explicit ModelChunkCoder(Arguments... arguments)
      : coder_(arguments...), model_(coder_) {}

  // Puts a byte in front of the record.
  void SetFront(uint8_t front) { front_ = front; }

  std::vector<uint8_t> Finish() override {
    std::vector<uint8_t> record = coder_.Finish();
    if (front_.has_value()) record.insert(record.begin(), *front_);
    return record;
  }
  H264SliceRead Write(const H264ParameterSets::Slice &slice,
                      std::span<const uint8_t> payload) override {
    model_.Begin(slice);
    return ReadH264Slice(slice, payload, model_);
  }
  uint64_t macroblocks() const override {
    if constexpr (requires { model_.macroblocks(); }) {
      return model_.macroblocks();
    }
    return 0;
  }
  bool Read(const H264ParameterSets::Slice &slice,
            std::vector<uint8_t> &payload) override {
    model_.Begin(slice);
    return WriteH264Slice(slice, model_, payload);
  }

 private:
  static_assert(Model::kKinds + SliceItems::kEndOfKinds <= Coder::kKinds);

  // The kinds of the model come before those of the items.
  bool Code(bool bit, uint32_t kind,
            std::span<const uint32_t> contexts) override {
    return coder_.Bit(bit, Model::kKinds + kind, 0, contexts);
  }

  std::optional<uint8_t> front_;
  Coder coder_;
  Model model_;
};

template <class Float>
using DeepChunkCoder = ModelChunkCoder<DeepCoder<Float>, H264DeepModel<Float>>;

template <class Float>
std::unique_ptr<H264ChunkCoder> DeepChunkWriter(uint32_t table_bits) {
  auto coder = std::make_unique<DeepChunkCoder<Float>>(table_bits);
  coder->SetFront(static_cast<uint8_t>(table_bits));
  return coder;
}

std::unique_ptr<H264ChunkCoder> ChunkWriter(const H264PackOptions &options) {
  switch (options.level) {
    case H264Level::kFast:
      return std::make_unique<FastChunkCoder<FastWriter>>();
    case H264Level::kSmall:
      return std::make_unique<ModelChunkCoder<MixingCoder, H264Model>>();
    case H264Level::kDeep:
      break;
  }
  return HasExactFloats() ? DeepChunkWriter<ExactFloat>(options.table_bits)
                          : DeepChunkWriter<SoftFloat>(options.table_bits);
}

class H264Rebuilder : public ChunkRebuilder {
 public:
  H264Rebuilder(const ChunkTable &table, std::vector<H264ParameterSets> sets,
                H264Level level, uint64_t most_macroblocks)
      : table_(table),
        all_sets_(std::move(sets)),
        level_(level),
        most_macroblocks_(most_macroblocks) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    ASSIGN_OR_RETURN(std::string record, table_.RecordOf(chunk));
    std::vector<uint8_t> rest(chunk.contents_size);
    RETURN_IF_ERROR(table_.contents().ReadAt(chunk.contents_offset, rest));
    if (record.empty()) return rest;
    std::span<const uint8_t> bytes = bedrock::BlobOf(record);
    if (level_ == H264Level::kFast) {
      return Rebuild(chunk, rest,
                     std::make_unique<FastChunkCoder<FastReader>>(bytes));
    }
    if (level_ == H264Level::kSmall) {
      return Rebuild(
          chunk, rest,
          std::make_unique<ModelChunkCoder<MixingCoder, H264Model>>(bytes));
    }
    uint32_t table_bits = bytes[0];
    if (table_bits < H264PackOptions::kFewestTableBits ||
        table_bits > H264PackOptions::kMostTableBits) {
      return DamagedSlices();
    }
    bytes = bytes.subspan(1);
    // If the processor's floating point got it wrong, integers still get it
    // right.
    absl::StatusOr<std::vector<uint8_t>> packed = Rebuild(
        chunk, rest,
        std::make_unique<DeepChunkCoder<ExactFloat>>(bytes, table_bits));
    if (packed.ok() && IsPackedOf(chunk, *packed)) return packed;
    return Rebuild(
        chunk, rest,
        std::make_unique<DeepChunkCoder<SoftFloat>>(bytes, table_bits));
  }

 private:
  absl::StatusOr<std::vector<uint8_t>> Rebuild(
      const Chunk &chunk, std::span<const uint8_t> left,
      std::unique_ptr<H264ChunkCoder> chunk_coder) const {
    H264ChunkCoder &coder = *chunk_coder;
    return RebuildSliceChunk(
        chunk, left, coder,
        [&](std::vector<uint8_t> &packed) { return Slice(coder, packed); });
  }

  absl::Status Slice(H264ChunkCoder &coder,
                     std::vector<uint8_t> &packed) const {
    if (coder.macroblocks() >= most_macroblocks_) return DamagedSlices();
    ASSIGN_OR_RETURN(H264ParameterSets sets, ReadSetsOfSlice(all_sets_, coder));
    uint32_t length_bytes = coder.LengthBytes(0);
    if (length_bytes > kMostLengthBytes) return DamagedSlices();
    std::vector<uint8_t> header = coder.Header({}, kMostHeader);
    if (header.empty()) return DamagedSlices();
    std::vector<uint8_t> payload(header.begin() + 1, header.end());
    std::optional<H264ParameterSets::Slice> slice =
        ReadSlice(sets, header[0], payload, level_ == H264Level::kDeep);
    if (!slice.has_value() || H264HeaderSize(slice->header) != payload.size()) {
      return DamagedSlices();
    }
    if (!coder.Read(*slice, payload)) return DamagedSlices();
    uint32_t zeros = coder.Zeros(0);
    if (zeros > kMostSliceZeros) return DamagedSlices();
    payload.resize(payload.size() + zeros);
    AppendUnit(std::span(header).first(1), payload, length_bytes, packed);
    return absl::OkStatus();
  }

  const ChunkTable &table_;
  const std::vector<H264ParameterSets> all_sets_;
  const H264Level level_;
  const uint64_t most_macroblocks_;
};

class H264Packer : public Function {
 public:
  H264Packer(H264Level level, uint64_t most_macroblocks)
      : level_(level), most_macroblocks_(most_macroblocks) {}

  std::string_view name() const override {
    switch (level_) {
      case H264Level::kFast:
        return "h264-fast-pack";
      case H264Level::kSmall:
        return "h264-pack";
      case H264Level::kDeep:
        break;
    }
    return "h264-deep-pack";
  }
  // Version 1 of h264-pack had another coder. It was taken out, as no store has
  // it.
  uint32_t version() const override {
    switch (level_) {
      case H264Level::kFast:
        return 1;
      case H264Level::kSmall:
        return 3;
      case H264Level::kDeep:
        break;
    }
    return 2;
  }
  bool keeps_work() const override { return true; }
  bool is_deep() const override { return level_ == H264Level::kDeep; }

  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return DamagedSlices();
    ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                     ChunkTable::Open(inputs[0], *inputs[1]));
    ASSIGN_OR_RETURN(
        std::vector<H264ParameterSets> sets,
        DecodeSliceSets<H264ParameterSets>(table->file_record(), kSetTypes));
    auto rebuilder = std::make_unique<H264Rebuilder>(
        *table, std::move(sets), level_, most_macroblocks_);
    return RebuiltChunks(std::move(table), std::move(rebuilder), kept_);
  }

 private:
  const H264Level level_;
  const uint64_t most_macroblocks_;
  mutable SharedBlocks kept_{kMostKept};
};

}  // namespace

namespace {

struct ParameterSet {
  uint32_t unit_type = 0;
  uint32_t id = 0;
  std::vector<uint8_t> payload;
};

std::optional<ParameterSet> ReadSet(std::span<const uint8_t> unit) {
  if (unit.empty() || unit.size() > kMostSliceSet) return std::nullopt;
  ParameterSet set = {.unit_type = unit[0] & 31U, .id = 0, .payload = {}};
  if (set.unit_type != kSequenceSet && set.unit_type != kPictureSet) {
    return std::nullopt;
  }
  std::optional<std::vector<uint8_t>> payload = UnescapeNal(unit.subspan(1));
  if (!payload.has_value()) return std::nullopt;
  set.payload = *std::move(payload);
  H264Bits bits(set.payload);
  // The profile and level.
  if (set.unit_type == kSequenceSet) bits.Bits(24);
  set.id = bits.Unsigned();
  // No slice can name another (7.4.2.1.1 and 7.4.2.2).
  if (!bits.ok() || set.id > (set.unit_type == kSequenceSet ? 31U : 255U)) {
    return std::nullopt;
  }
  return set;
}

// Whether nothing but zeros comes after a slice, and not too many.
bool IsSliceEnd(std::span<const uint8_t> after) {
  return after.size() <= kMostSliceZeros &&
         std::ranges::all_of(after, [](uint8_t byte) { return byte == 0; });
}

// The most slices of a chunk that are kept to be written again.
constexpr size_t kMostKeptSlices = 1000;

absl::Status ReadInTwoWays() {
  return absl::InternalError("A slice was read in two ways");
}

}  // namespace

// A slice of the chunk, to write it again.
struct H264PackWriter::Kept {
  H264ParameterSets::Slice slice;
  std::optional<uint32_t> sequence;
  std::optional<uint32_t> picture;
  uint32_t length_bytes = 0;
  // Where it is in the chunk, with the bytes that say how long it is.
  size_t begin = 0;
  size_t end = 0;
  uint32_t gap = 0;
};

bool H264Stream::Show(std::span<const uint8_t> unit) {
  std::optional<ParameterSet> set = ReadSet(unit);
  if (!set.has_value()) return false;
  sets_.Read(set->unit_type, set->payload);
  payloads_[{set->unit_type, set->id}] = std::move(set->payload);
  return true;
}

bool H264Stream::Has(std::span<const uint8_t> unit) const {
  std::optional<ParameterSet> set = ReadSet(unit);
  if (!set.has_value()) return false;
  auto place = payloads_.find({set->unit_type, set->id});
  return place != payloads_.end() && place->second == set->payload;
}

H264PackWriter::H264PackWriter(const H264PackOptions &options,
                               const bedrock::FileDescriptor &rest,
                               const bedrock::FileDescriptor &record)
    : options_(options),
      chunks_(4 * options.usual_chunk, SIZE_MAX, rest, record),
      looks_first_(options.level == H264Level::kDeep) {}

H264PackWriter::~H264PackWriter() = default;

absl::Status H264PackWriter::Rest(std::span<const uint8_t> bytes) {
  return chunks_.Rest(bytes);
}

H264SliceBeginning H264PackWriter::Look(const H264Stream &stream,
                                        std::span<const uint8_t> begin,
                                        bool only_next) {
  if (begin.empty()) return {};
  uint32_t type = begin[0] & 31U;
  if (type != 1 && type != 5) return {};
  // UnescapeNal does not take a unit that is cut anywhere.
  std::vector<uint8_t> payload;
  NalUnescaper unescaper;
  for (uint8_t byte : begin.subspan(1)) {
    NalUnescaper::Byte kind = unescaper.Step(byte);
    if (kind == NalUnescaper::Byte::kWrong) return {};
    if (kind == NalUnescaper::Byte::kPayload) payload.push_back(byte);
  }
  std::optional<H264ParameterSets::Slice> slice =
      ReadSlice(stream.sets_, begin[0], payload, /*is_deep=*/false);
  if (!slice.has_value()) return {};
  uint32_t frame = slice->header.frame_number;
  uint32_t next = (stream.last_frame_ + 1) &
                  ((uint32_t{1} << slice->sequence.frame_number_bits) - 1);
  if (only_next && frame != 0 && frame != stream.last_frame_ && frame != next) {
    return {};
  }
  return LookAtH264Slice(*slice, payload);
}

absl::StatusOr<bool> H264PackWriter::Slice(H264Stream &stream,
                                           std::span<const uint8_t> unit,
                                           size_t length_bytes) {
  if (unit.empty() || length_bytes > kMostLengthBytes ||
      (length_bytes != 0 && unit.size() >> (8 * length_bytes) != 0)) {
    return false;
  }
  std::optional<std::vector<uint8_t>> payload = UnescapeNal(unit.subspan(1));
  if (!payload.has_value()) return false;
  std::optional<H264ParameterSets::Slice> slice =
      ReadSlice(stream.sets_, unit[0], *payload,
                options_.level == H264Level::kDeep);
  if (!slice.has_value()) return false;
  // What reads a chunk has no more than the header.
  size_t size = H264HeaderSize(slice->header);
  if (size >= kMostHeader) return false;

  // Whether the unit is a slice is not known yet. So one that is none may also
  // end a full chunk, and is then at the beginning of the next.
  uint64_t most_macroblocks = options_.most_macroblocks.value_or(
      H264PackOptions::MostMacroblocks(options_.level));
  if (chunks_.size() >= 4 * options_.usual_chunk ||
      (chunks_.coder() != nullptr &&
       chunks_.coder()->macroblocks() >= most_macroblocks) ||
      (slice->header.first_macroblock == 0 &&
       chunks_.size() >= options_.usual_chunk)) {
    RETURN_IF_ERROR(chunks_.End());
  }
  SeeChunk();

  const std::vector<uint8_t> &sequence =
      stream.payloads_[{kSequenceSet, slice->parameters.sequence}];
  const std::vector<uint8_t> &picture =
      stream.payloads_[{kPictureSet, slice->header.picture_set}];
  Kept kept = {.slice = *slice,
               .sequence = chunks_.files().Find(kSequenceSet, sequence),
               .picture = chunks_.files().Find(kPictureSet, picture),
               .length_bytes = static_cast<uint32_t>(length_bytes)};
  // A set that no slice needs is not to have a number.
  bool looks_first = looks_first_ || !kept.sequence.has_value() ||
                     !kept.picture.has_value();
  if (looks_first) {
    std::optional<size_t> end = CheckH264Slice(*slice, *payload);
    if (!end.has_value() || !IsSliceEnd(std::span(*payload).subspan(*end))) {
      return false;
    }
    kept.sequence = chunks_.files().NumberOf(kSequenceSet, sequence);
    kept.picture = chunks_.files().NumberOf(kPictureSet, picture);
    if (!kept.sequence.has_value() || !kept.picture.has_value()) return false;
  }

  H264ChunkCoder &chunk =
      chunks_.BeginSlice([&] { return ChunkWriter(options_); });
  if (!Write(kept, unit[0], *payload, chunk)) {
    if (looks_first) return ReadInTwoWays();
    RETURN_IF_ERROR(Undo());
    return false;
  }
  stream.last_frame_ = slice->header.frame_number;
  kept.begin = chunks_.size();
  kept.gap = chunks_.gap();
  chunks_.EndSlice(unit.first(1), *payload, length_bytes);
  kept.end = chunks_.size();
  if (kept_.size() == kMostKeptSlices) looks_first_ = true;
  if (!looks_first_) kept_.push_back(std::move(kept));
  return true;
}

void H264PackWriter::SeeChunk() {
  if (kept_of_ == chunks_.number()) return;
  kept_of_ = chunks_.number();
  kept_.clear();
  looks_first_ = options_.level == H264Level::kDeep;
}

bool H264PackWriter::Write(const Kept &kept, uint8_t type,
                           std::span<const uint8_t> payload,
                           H264ChunkCoder &chunk) {
  chunk.SequenceNumber(kept.sequence.value_or(0));
  chunk.PictureNumber(kept.picture.value_or(0));
  chunk.LengthBytes(kept.length_bytes);
  size_t size = H264HeaderSize(kept.slice.header);
  if (size > payload.size()) return false;
  std::vector<uint8_t> header = {type};
  header.insert(header.end(), payload.begin(),
                payload.begin() + static_cast<ptrdiff_t>(size));
  ClearH264Data(kept.slice, header);
  chunk.Header(header, kMostHeader);
  H264SliceRead read = chunk.Write(kept.slice, payload);
  if (!read.is_slice) return false;
  std::span<const uint8_t> after = payload.subspan(read.end);
  if (!IsSliceEnd(after)) return false;
  chunk.Zeros(static_cast<uint32_t>(after.size()));
  return true;
}

absl::Status H264PackWriter::Undo() {
  std::unique_ptr<H264ChunkCoder> chunk;
  if (!kept_.empty()) chunk = ChunkWriter(options_);
  for (const Kept &kept : kept_) {
    std::span<const uint8_t> unit =
        chunks_.packed()
            .first(kept.end)
            .subspan(kept.begin + kept.length_bytes);
    std::optional<std::vector<uint8_t>> payload = UnescapeNal(unit.subspan(1));
    if (!payload.has_value()) return ReadInTwoWays();
    chunk->IsSlice(true);
    chunk->Gap(kept.gap);
    if (!Write(kept, unit[0], *payload, *chunk)) return ReadInTwoWays();
  }
  chunks_.Undo(std::move(chunk));
  kept_.clear();
  looks_first_ = true;
  return absl::OkStatus();
}

absl::StatusOr<H264PackWriter::Written> H264PackWriter::Finish() {
  RETURN_IF_ERROR(chunks_.End());
  return chunks_.files().Finish();
}

std::unique_ptr<const Function> H264PackWithLimit(
    H264Level level, uint64_t most_macroblocks) {
  return std::make_unique<H264Packer>(level, most_macroblocks);
}

std::unique_ptr<const Function> H264FastPackFunction() {
  return H264PackWithLimit(
      H264Level::kFast, H264PackOptions::MostMacroblocks(H264Level::kFast));
}

std::unique_ptr<const Function> H264PackFunction() {
  // Version 3 wrote longer chunks before it had MostMacroblocks().
  return H264PackWithLimit(H264Level::kSmall,
                           std::numeric_limits<uint64_t>::max());
}

std::unique_ptr<const Function> H264DeepPackFunction() {
  return H264PackWithLimit(
      H264Level::kDeep, H264PackOptions::MostMacroblocks(H264Level::kDeep));
}

}  // namespace refold
