// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_pack.h"

#include <algorithm>
#include <array>
#include <bit>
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
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/deep_coder.h"
#include "refold/exact_float.h"
#include "refold/h264_deep_model.h"
#include "refold/h264_headers.h"
#include "refold/h264_model.h"
#include "refold/h264_nal.h"
#include "refold/h264_slice.h"
#include "refold/h264_syntax.h"
#include "refold/mixing_coder.h"
#include "refold/shared_blocks.h"

namespace refold {
namespace {

// The record of all chunks is each parameter set: the type of its unit and its
// payload.
//
// That of a chunk is nothing if it has no slice. Otherwise it is what
// H264ChunkCoder writes: slices, each with the numbers of its two sets.

constexpr uint32_t kSequenceSet = 7;
constexpr uint32_t kPictureSet = 8;
// Longer ones stay in the rest, and so do slices with more zeros behind them.
constexpr size_t kMostSet = 4096;
constexpr size_t kMostZeros = 4096;
// How many sets a record may have.
constexpr size_t kMostSets = 4096;
constexpr size_t kMostLengthBytes = 4;
constexpr size_t kMostHeader = H264PackWriter::kMostHeader;
// The most that the chunks keep in memory after they were made.
constexpr uint64_t kMostKept = uint64_t{32} << 20;

// Kinds of bits. Those of the model come before them.
enum Kind : uint32_t {
  kIsSlice,
  kHeaderByte,
  // Each number takes three.
  kLengthBytes,
  kGap = kLengthBytes + 3,
  kSequenceNumber = kGap + 3,
  kPictureNumber = kSequenceNumber + 3,
  kHeaderSize = kPictureNumber + 3,
  kZeros = kHeaderSize + 3,
  kEndOfKinds = kZeros + 3,
};
static_assert(H264Model::kKinds + kEndOfKinds <= MixingCoder::kKinds);
static_assert(H264DeepModel<ExactFloat>::kKinds + kEndOfKinds <=
              DeepCoder<ExactFloat>::kKinds);

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of H.264 slices");
}

size_t HeaderSize(const H264SliceHeader &header) {
  return (header.data_bit + 7) / 8;
}

// The slice that a unit is, of which `header` are the first bytes of the
// payload, up to its data at least. nullopt if it cannot be stored.
std::optional<H264ParameterSets::Slice> ReadSlice(
    const H264ParameterSets &sets, uint8_t unit_header,
    std::span<const uint8_t> header, bool is_deep) {
  std::optional<H264ParameterSets::Slice> slice =
      sets.ReadSlice(unit_header & 31U, unit_header >> 5 & 3U, header);
  if (!slice.has_value() || !CanWalkH264Slice(*slice) ||
      !H264Model::Knows(slice->sequence) ||
      (is_deep && !H264DeepModel<ExactFloat>::Knows(*slice))) {
    return std::nullopt;
  }
  if (HeaderSize(slice->header) > header.size()) return std::nullopt;
  return slice;
}

}  // namespace

// Codes the items of a chunk, both ways: each method takes what is written, and
// returns what was, as those of MixingCoder.
class H264ChunkCoder {
 public:
  H264ChunkCoder() = default;
  virtual ~H264ChunkCoder();
  H264ChunkCoder(const H264ChunkCoder &) = delete;
  H264ChunkCoder &operator=(const H264ChunkCoder &) = delete;

  virtual std::vector<uint8_t> Finish() = 0;
  // The slice's elements, from one that writes or to one that reads. False if
  // they are no slice.
  virtual bool Write(const H264ParameterSets::Slice &slice,
                     H264Syntax<H264BitsIn> &in) = 0;
  virtual bool Read(const H264ParameterSets::Slice &slice,
                    H264Syntax<H264BitsOut> &out) = 0;

  // Whether another slice comes.
  bool IsSlice(bool value) { return Bit(value, kIsSlice, {0}); }
  // How many bytes of the rest are before a slice.
  uint32_t Gap(uint32_t value) { return Number(value, kGap, last_gap_); }
  // How many bytes say how long a unit is.
  uint32_t LengthBytes(uint32_t value) {
    return Number(value, kLengthBytes, last_length_bytes_);
  }
  // Which sets of the file the slice needs.
  uint32_t SequenceNumber(uint32_t value) {
    return Number(value, kSequenceNumber, last_sequence_);
  }
  uint32_t PictureNumber(uint32_t value) {
    return Number(value, kPictureNumber, last_picture_);
  }
  // How many zeros are after a slice.
  uint32_t Zeros(uint32_t value) { return Number(value, kZeros, last_zeros_); }

  // The first byte of a unit and the payload up to the slice's data, which is
  // at most kMostHeader. If it reads, the result may be empty: then there was
  // no such.
  std::vector<uint8_t> Header(std::span<const uint8_t> header) {
    uint8_t first = Byte(header.empty() ? 0 : header[0], {0, last_first_});
    // Headers of the same kind of unit are much alike.
    std::vector<uint8_t> &last = last_headers_[first & 31U];
    uint32_t size = Number(static_cast<uint32_t>(header.size()), kHeaderSize,
                           last_header_size_);
    if (size == 0 || size > kMostHeader) return {};
    std::vector<uint8_t> result = {first};
    for (uint32_t i = 1; i < size; ++i) {
      uint32_t before = i < last.size() ? last[i] : 256U;
      uint32_t place = std::min(i, 63U) * 257 + before;
      result.push_back(Byte(i < header.size() ? header[i] : 0,
                            {i, place, place * 256 + result.back()}));
    }
    last_first_ = first;
    last = result;
    return result;
  }

 private:
  virtual bool Code(bool bit, uint32_t kind,
                    std::span<const uint32_t> contexts) = 0;

  bool Bit(bool bit, uint32_t kind, std::initializer_list<uint32_t> contexts) {
    return Code(bit, kind, std::span(contexts.begin(), contexts.end()));
  }

  uint8_t Byte(uint8_t value, std::initializer_list<uint32_t> contexts) {
    std::array<uint32_t, 3> all = {};
    // The bits so far, behind a 1.
    uint32_t node = 1;
    for (uint32_t i = 8; i > 0; --i) {
      size_t count = 0;
      for (uint32_t context : contexts) all[count++] = context * 256 + node;
      bool bit = Code((value >> (i - 1) & 1) != 0, kHeaderByte,
                      std::span(all).first(count));
      node = node * 2 + (bit ? 1 : 0);
    }
    return static_cast<uint8_t>(node);
  }

  // Often it is `last`, which it is from then on. Otherwise it is written as
  // how many bits it has, and those.
  uint32_t Number(uint32_t value, uint32_t kind, uint32_t &last) {
    if (Bit(value == last, kind, {0, last})) return last;
    auto bits = static_cast<uint32_t>(std::bit_width(value));
    uint32_t count = 0;
    while (count < 32 && Bit(count < bits, kind + 1, {count})) ++count;
    uint32_t result = count == 0 ? 0 : 1;
    for (uint32_t i = count; i > 1; --i) {
      bool bit = (value >> (i - 2) & 1) != 0;
      bit = Bit(bit, kind + 2, {count * 64 + i, result});
      result = result * 2 + (bit ? 1 : 0);
    }
    last = result;
    return result;
  }

  uint32_t last_gap_ = 0;
  uint32_t last_length_bytes_ = 0;
  uint32_t last_sequence_ = 0;
  uint32_t last_picture_ = 0;
  uint32_t last_zeros_ = 0;
  uint32_t last_header_size_ = 0;
  uint32_t last_first_ = 0;
  std::array<std::vector<uint8_t>, 32> last_headers_;
};

H264ChunkCoder::~H264ChunkCoder() = default;

namespace {

// With a coder, and a model of H.264 that writes to it.
template <class Coder, class Model>
class ModelChunkCoder : public H264ChunkCoder {
 public:
  // `arguments` are those of the coder.
  template <class... Arguments>
  explicit ModelChunkCoder(Arguments... arguments)
      : coder_(arguments...), model_(coder_) {}

  std::vector<uint8_t> Finish() override { return coder_.Finish(); }
  bool Write(const H264ParameterSets::Slice &slice,
             H264Syntax<H264BitsIn> &in) override {
    model_.Begin(slice);
    return H264Walk(slice, in, model_).Run();
  }
  bool Read(const H264ParameterSets::Slice &slice,
            H264Syntax<H264BitsOut> &out) override {
    model_.Begin(slice);
    return H264Walk(slice, model_, out).Run();
  }

 private:
  bool Code(bool bit, uint32_t kind,
            std::span<const uint32_t> contexts) override {
    return coder_.Bit(bit, Model::kKinds + kind, 0, contexts);
  }

  Coder coder_;
  Model model_;
};

template <class Float>
using DeepChunkCoder = ModelChunkCoder<DeepCoder<Float>, H264DeepModel<Float>>;

std::unique_ptr<H264ChunkCoder> ChunkWriter(const H264PackOptions &options) {
  if (!options.is_deep) {
    return std::make_unique<ModelChunkCoder<MixingCoder, H264Model>>();
  }
  if (HasExactFloats()) {
    return std::make_unique<DeepChunkCoder<ExactFloat>>(options.table_bits);
  }
  return std::make_unique<DeepChunkCoder<SoftFloat>>(options.table_bits);
}

// Each set of the file, read by itself.
absl::StatusOr<std::vector<H264ParameterSets>> DecodeSets(
    std::string_view record) {
  std::vector<H264ParameterSets> sets;
  Decoder decoder = {.left = record};
  while (!decoder.left.empty()) {
    uint64_t type = decoder.ShortNumber();
    std::string_view payload = decoder.Text();
    if (!decoder.ok || (type != kSequenceSet && type != kPictureSet) ||
        payload.size() > kMostSet || sets.size() == kMostSets) {
      return Damaged();
    }
    sets.emplace_back().Read(static_cast<uint32_t>(type),
                             bedrock::BlobOf(payload));
  }
  return sets;
}

void AppendUnit(uint8_t first, std::span<const uint8_t> payload,
                size_t length_bytes, std::vector<uint8_t> &out) {
  std::vector<uint8_t> escaped = EscapeNal(payload);
  size_t size = 1 + escaped.size();
  for (size_t i = length_bytes; i > 0; --i) {
    out.push_back(static_cast<uint8_t>(size >> (8 * (i - 1))));
  }
  out.push_back(first);
  out.insert(out.end(), escaped.begin(), escaped.end());
}

class H264Rebuilder : public ChunkRebuilder {
 public:
  H264Rebuilder(std::shared_ptr<const ChunkTable> table,
                std::vector<H264ParameterSets> sets, bool is_deep)
      : table_(std::move(table)),
        all_sets_(std::move(sets)),
        is_deep_(is_deep) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    const Chunk &chunk = table_->chunks()[index];
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
    std::vector<uint8_t> rest(chunk.contents_size);
    RETURN_IF_ERROR(table_->contents().ReadAt(chunk.contents_offset, rest));
    if (record.empty()) return rest;
    std::span<const uint8_t> bytes = bedrock::BlobOf(record);
    if (!is_deep_) {
      return Rebuild(
          chunk, rest,
          std::make_unique<ModelChunkCoder<MixingCoder, H264Model>>(bytes));
    }
    uint32_t table_bits = bytes[0];
    if (table_bits < H264PackOptions::kFewestTableBits ||
        table_bits > H264PackOptions::kMostTableBits) {
      return Damaged();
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
    std::vector<uint8_t> packed;
    while (coder.IsSlice(false)) {
      uint32_t gap = coder.Gap(0);
      if (gap > left.size()) return Damaged();
      packed.insert(packed.end(), left.begin(), left.begin() + gap);
      left = left.subspan(gap);
      RETURN_IF_ERROR(Slice(coder, packed));
      if (packed.size() > chunk.packed_size) return Damaged();
    }
    packed.insert(packed.end(), left.begin(), left.end());
    return packed;
  }

  absl::Status Slice(H264ChunkCoder &coder,
                     std::vector<uint8_t> &packed) const {
    H264ParameterSets sets;
    for (uint32_t number : {coder.SequenceNumber(0), coder.PictureNumber(0)}) {
      if (number >= all_sets_.size()) return Damaged();
      sets.Take(all_sets_[number]);
    }
    uint32_t length_bytes = coder.LengthBytes(0);
    if (length_bytes > kMostLengthBytes) return Damaged();
    std::vector<uint8_t> header = coder.Header({});
    if (header.empty()) return Damaged();
    std::vector<uint8_t> payload(header.begin() + 1, header.end());
    std::optional<H264ParameterSets::Slice> slice =
        ReadSlice(sets, header[0], payload, is_deep_);
    if (!slice.has_value() || HeaderSize(slice->header) != payload.size()) {
      return Damaged();
    }
    H264BitsOut bits(payload);
    H264Syntax out(bits, slice->header);
    if (!coder.Read(*slice, out)) return Damaged();
    uint32_t zeros = coder.Zeros(0);
    if (zeros > kMostZeros) return Damaged();
    payload.resize(payload.size() + zeros);
    AppendUnit(header[0], payload, length_bytes, packed);
    return absl::OkStatus();
  }

  std::shared_ptr<const ChunkTable> table_;
  const std::vector<H264ParameterSets> all_sets_;
  const bool is_deep_;
};

class H264Packer : public Function {
 public:
  explicit H264Packer(bool is_deep) : is_deep_(is_deep) {}

  std::string_view name() const override {
    return is_deep_ ? "h264-deep-pack" : "h264-pack";
  }
  // Version 1 of h264-pack had another coder. It was taken out, as no store has
  // it.
  uint32_t version() const override { return is_deep_ ? 1 : 2; }
  bool keeps_work() const override { return true; }
  bool is_deep() const override { return is_deep_; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 2 || !parameters.empty()) return Damaged();
    ASSIGN_OR_RETURN(
        std::shared_ptr<const ChunkTable> table,
        ChunkTable::Open(std::move(inputs[0]), std::move(inputs[1])));
    ASSIGN_OR_RETURN(std::vector<H264ParameterSets> sets,
                     DecodeSets(table->file_record()));
    return RebuiltChunks(
        table,
        std::make_unique<H264Rebuilder>(table, std::move(sets), is_deep_),
        kept_);
  }

 private:
  const bool is_deep_;
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(kMostKept);
};

}  // namespace

namespace {

struct ParameterSet {
  uint32_t unit_type = 0;
  uint32_t id = 0;
  std::vector<uint8_t> payload;
};

std::optional<ParameterSet> ReadSet(std::span<const uint8_t> unit) {
  if (unit.empty() || unit.size() > kMostSet) return std::nullopt;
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

}  // namespace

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
    : options_(options), rest_file_(rest), table_(record) {}

H264PackWriter::~H264PackWriter() = default;

absl::Status H264PackWriter::Rest(std::span<const uint8_t> bytes) {
  size_t most = 4 * options_.usual_chunk;
  while (!bytes.empty()) {
    if (packed_.size() >= most) RETURN_IF_ERROR(EndChunk());
    std::span<const uint8_t> part =
        bytes.first(std::min(bytes.size(), most - packed_.size()));
    packed_.insert(packed_.end(), part.begin(), part.end());
    rest_.insert(rest_.end(), part.begin(), part.end());
    gap_ += static_cast<uint32_t>(part.size());
    bytes = bytes.subspan(part.size());
  }
  return absl::OkStatus();
}

std::optional<uint32_t> H264PackWriter::NumberOf(
    uint32_t unit_type, const std::vector<uint8_t> &payload) {
  std::string text(payload.begin(), payload.end());
  auto place = set_numbers_.find({unit_type, text});
  if (place != set_numbers_.end()) return place->second;
  if (set_numbers_.size() == kMostSets) return std::nullopt;
  AppendShortNumber(sets_record_, unit_type);
  AppendText(sets_record_, text);
  auto number = static_cast<uint32_t>(set_numbers_.size());
  set_numbers_[{unit_type, std::move(text)}] = number;
  return number;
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
      ReadSlice(stream.sets_, unit[0], *payload, options_.is_deep);
  if (!slice.has_value()) return false;
  // What reads a chunk has no more than the header.
  size_t size = HeaderSize(slice->header);
  if (size >= kMostHeader) return false;
  std::optional<size_t> end = CheckH264Slice(*slice, *payload);
  if (!end.has_value() || payload->size() - *end > kMostZeros) return false;
  // If more than zeros follows, this was not all of it, or no slice.
  if (std::ranges::any_of(std::span(*payload).subspan(*end),
                          [](uint8_t byte) { return byte != 0; })) {
    return false;
  }

  uint32_t sequence_id = slice->parameters.sequence;
  std::optional<uint32_t> sequence =
      NumberOf(kSequenceSet, stream.payloads_[{kSequenceSet, sequence_id}]);
  std::optional<uint32_t> picture = NumberOf(
      kPictureSet, stream.payloads_[{kPictureSet, slice->header.picture_set}]);
  if (!sequence.has_value() || !picture.has_value()) return false;

  if (packed_.size() >= 4 * options_.usual_chunk ||
      (slice->header.first_macroblock == 0 &&
       packed_.size() >= options_.usual_chunk)) {
    RETURN_IF_ERROR(EndChunk());
  }
  if (chunk_ == nullptr) chunk_ = ChunkWriter(options_);
  stream.last_frame_ = slice->header.frame_number;
  chunk_->IsSlice(true);
  chunk_->Gap(std::exchange(gap_, 0));
  chunk_->SequenceNumber(*sequence);
  chunk_->PictureNumber(*picture);
  chunk_->LengthBytes(static_cast<uint32_t>(length_bytes));
  std::vector<uint8_t> header = {unit[0]};
  header.insert(header.end(), payload->begin(),
                payload->begin() + static_cast<ptrdiff_t>(size));
  chunk_->Header(header);
  H264BitsIn bits(std::span(*payload).subspan(size));
  H264Syntax in(bits, slice->header);
  if (!chunk_->Write(*slice, in)) {
    return absl::InternalError("A slice was read in two ways");
  }
  chunk_->Zeros(static_cast<uint32_t>(payload->size() - *end));
  AppendUnit(unit[0], *payload, length_bytes, packed_);
  ++written_.slices;
  written_.slice_bytes += unit.size();
  return true;
}

absl::Status H264PackWriter::EndChunk() {
  if (!packed_.empty()) {
    std::string record;
    if (chunk_ != nullptr) {
      chunk_->IsSlice(false);
      std::vector<uint8_t> items = chunk_->Finish();
      if (options_.is_deep) {
        record += static_cast<char>(options_.table_bits);
      }
      record.append(items.begin(), items.end());
    }
    RETURN_IF_ERROR(table_.Add(written_.rest, rest_.size(), packed_, record));
  }
  std::span<const uint8_t> left = rest_;
  while (!left.empty()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pwrite(
                                       rest_file_, left.data(), left.size(),
                                       static_cast<off_t>(written_.rest)));
    written_.rest += count;
    left = left.subspan(count);
  }
  packed_.clear();
  rest_.clear();
  gap_ = 0;
  chunk_ = nullptr;
  return absl::OkStatus();
}

absl::StatusOr<H264PackWriter::Written> H264PackWriter::Finish() {
  RETURN_IF_ERROR(EndChunk());
  ASSIGN_OR_RETURN(written_.record, table_.Finish(sets_record_));
  return written_;
}

std::shared_ptr<const Function> H264PackFunction() {
  return std::make_shared<H264Packer>(/*is_deep=*/false);
}

std::shared_ptr<const Function> H264DeepPackFunction() {
  return std::make_shared<H264Packer>(/*is_deep=*/true);
}

}  // namespace refold
