// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_pack.h"

#include <algorithm>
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

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/sensor_fit.h"
#include "refold/sensor_model.h"
#include "refold/shared_blocks.h"
#include "refold/ten_bits.h"

namespace refold {
namespace {

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a sensor's picture");
}

// How a picture has its samples.
class SampleBytes {
 public:
  explicit SampleBytes(bool has_lenses)
      : ten_bits_(has_lenses),
        group_samples_(has_lenses ? kTenBitSamples : 1),
        group_bytes_(has_lenses ? kTenBitBytes : 2) {}

  bool CanBeWidth(uint64_t width) const {
    return width >= 2 && width <= kMostSensorWidth &&
           width % group_samples_ == 0;
  }
  uint64_t InRow(uint64_t width) const {
    return width / group_samples_ * group_bytes_;
  }

  std::vector<uint16_t> Unpack(std::span<const uint8_t> bytes) const {
    std::vector<uint16_t> samples;
    samples.reserve(bytes.size() / group_bytes_ * group_samples_);
    for (; !bytes.empty(); bytes = bytes.subspan(group_bytes_)) {
      if (ten_bits_) {
        TenBitBytes group;
        std::ranges::copy(bytes.first<kTenBitBytes>(), group.begin());
        std::ranges::copy(TenBitSamplesOf(group), std::back_inserter(samples));
      } else {
        samples.push_back(static_cast<uint16_t>(bytes[0] | bytes[1] << 8));
      }
    }
    return samples;
  }
  // kDataLoss if one has too many bits.
  absl::StatusOr<std::vector<uint8_t>> Pack(
      std::span<const uint16_t> samples) const {
    std::vector<uint8_t> bytes;
    bytes.reserve(samples.size() / group_samples_ * group_bytes_);
    for (; !samples.empty(); samples = samples.subspan(group_samples_)) {
      if (ten_bits_) {
        TenBitSamples group;
        std::ranges::copy(samples.first<kTenBitSamples>(), group.begin());
        if (std::ranges::max(group) > kMostTenBitSample) return Damaged();
        std::ranges::copy(TenBitBytesOf(group), std::back_inserter(bytes));
      } else {
        bytes.push_back(static_cast<uint8_t>(samples[0] & 0xFF));
        bytes.push_back(static_cast<uint8_t>(samples[0] >> 8));
      }
    }
    return bytes;
  }

 private:
  bool ten_bits_;
  size_t group_samples_;
  size_t group_bytes_;
};

class PictureRebuilder : public ChunkRebuilder {
 public:
  PictureRebuilder(std::shared_ptr<const ChunkTable> table, size_t width,
                   bool has_lenses)
      : table_(std::move(table)), width_(width), has_lenses_(has_lenses) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    SampleBytes form(has_lenses_);
    uint64_t row_bytes = form.InRow(width_);
    ASSIGN_OR_RETURN(Chunk chunk, table_->ChunkAt(index));
    uint64_t size = chunk.packed_size;
    if (size % row_bytes != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(chunk));
    ASSIGN_OR_RETURN(
        std::vector<uint16_t> samples,
        ReadSensorChunk(record, width_, size / row_bytes, has_lenses_));
    return form.Pack(samples);
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
  size_t width_;
  bool has_lenses_;
};

class PictureMaker : public Function {
 public:
  explicit PictureMaker(bool has_lenses) : has_lenses_(has_lenses) {}

  std::string_view name() const override {
    return has_lenses_ ? "lens-picture" : "sensor-picture";
  }
  uint32_t version() const override { return 2; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) return Damaged();
    // A record has all that a picture is made from, so there are no contents.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> nothing, Join({}));
    ASSIGN_OR_RETURN(std::shared_ptr<const ChunkTable> table,
                     ChunkTable::Open(nothing, std::move(inputs[0])));
    Decoder decoder = {.left = table->file_record()};
    uint64_t width = decoder.ShortNumber();
    if (!decoder.ok || !decoder.left.empty() ||
        !SampleBytes(has_lenses_).CanBeWidth(width)) {
      return Damaged();
    }
    return RebuiltChunks(
        table, std::make_unique<PictureRebuilder>(table, width, has_lenses_),
        kept_);
  }

 private:
  bool has_lenses_;
  // Some chunks of a large picture.
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{32} << 20);
};

}  // namespace

absl::StatusOr<bool> WriteSensorPicture(const SensorPackOptions &options,
                                        const Bytes &picture, size_t width,
                                        const bedrock::FileDescriptor &out) {
  SampleBytes form(options.has_lenses);
  if (!form.CanBeWidth(width)) return false;
  uint64_t row_bytes = form.InRow(width);
  if (picture.size() == 0 || picture.size() % row_bytes != 0 ||
      options.chunk_rows > kMostSensorSamples / width / 2) {
    return false;
  }
  ChunkTableWriter table(out);
  for (uint64_t offset = 0; offset < picture.size();) {
    uint64_t rows = (picture.size() - offset) / row_bytes;
    if (rows > options.chunk_rows + options.chunk_rows / 2) {
      rows = options.chunk_rows;
    }
    std::vector<uint8_t> bytes(rows * row_bytes);
    RETURN_IF_ERROR(picture.ReadAt(offset, bytes));
    std::vector<uint16_t> samples = form.Unpack(bytes);
    std::optional<SensorModel> model =
        FitSensorModel(width, samples, options.has_lenses);
    if (!model.has_value()) return false;
    RETURN_IF_ERROR(
        table.Add(0, 0, bytes, WriteSensorChunk(*model, width, samples)));
    offset += bytes.size();
  }
  std::string file_record;
  AppendShortNumber(file_record, width);
  RETURN_IF_ERROR(table.Finish(file_record).status());
  return true;
}

std::shared_ptr<const Function> SensorPictureFunction() {
  return std::make_shared<PictureMaker>(/*has_lenses=*/false);
}
std::shared_ptr<const Function> LensPictureFunction() {
  return std::make_shared<PictureMaker>(/*has_lenses=*/true);
}

}  // namespace refold
