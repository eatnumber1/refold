// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sensor_pack.h"

#include <algorithm>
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

namespace refold {
namespace {

constexpr size_t kSampleBytes = 2;

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of a sensor's picture");
}

class PictureRebuilder : public ChunkRebuilder {
 public:
  PictureRebuilder(std::shared_ptr<const ChunkTable> table, size_t width)
      : table_(std::move(table)), width_(width) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    uint64_t row_bytes = width_ * kSampleBytes;
    uint64_t size = table_->chunks()[index].packed_size;
    if (size % row_bytes != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
    ASSIGN_OR_RETURN(std::vector<uint16_t> samples,
                     ReadSensorChunk(record, width_, size / row_bytes));
    std::vector<uint8_t> bytes;
    bytes.reserve(samples.size() * kSampleBytes);
    for (uint16_t sample : samples) {
      bytes.push_back(static_cast<uint8_t>(sample & 0xFF));
      bytes.push_back(static_cast<uint8_t>(sample >> 8));
    }
    return bytes;
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
  size_t width_;
};

class PictureMaker : public Function {
 public:
  std::string_view name() const override { return "sensor-picture"; }
  uint32_t version() const override { return 1; }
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
    if (!decoder.ok || !decoder.left.empty() || width < 2 ||
        width > kMostSensorWidth) {
      return Damaged();
    }
    return RebuiltChunks(
        table, std::make_unique<PictureRebuilder>(table, width), kept_);
  }

 private:
  // Some chunks of a large picture.
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{32} << 20);
};

}  // namespace

absl::StatusOr<bool> WriteSensorPicture(const SensorPackOptions &options,
                                        const Bytes &picture, size_t width,
                                        const bedrock::FileDescriptor &out) {
  uint64_t row_bytes = uint64_t{width} * kSampleBytes;
  if (width < 2 || width > kMostSensorWidth || picture.size() == 0 ||
      picture.size() % row_bytes != 0 ||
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
    std::vector<uint16_t> samples(bytes.size() / kSampleBytes);
    for (size_t i = 0; i < samples.size(); ++i) {
      samples[i] = static_cast<uint16_t>(bytes[2 * i] | bytes[2 * i + 1] << 8);
    }
    std::optional<SensorModel> model = FitSensorModel(width, samples);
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
  return std::make_shared<PictureMaker>();
}

}  // namespace refold
