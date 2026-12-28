// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_pack.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/join.h"
#include "refold/core/pieces.h"
#include "refold/shared_blocks.h"
#include "refold/sound_deep_model.h"
#include "refold/sound_model.h"
#include "refold/sound_values.h"

namespace refold {
namespace {

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of sound");
}

class SoundRebuilder : public ChunkRebuilder {
 public:
  SoundRebuilder(std::shared_ptr<const ChunkTable> table, size_t channels,
                 SoundValues values, bool is_deep)
      : table_(std::move(table)),
        channels_(channels),
        values_(std::move(values)),
        is_deep_(is_deep) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    uint64_t frame_bytes = channels_ * kSoundSampleBytes;
    ASSIGN_OR_RETURN(Chunk chunk, table_->ChunkAt(index));
    uint64_t size = chunk.packed_size;
    if (size % frame_bytes != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(chunk));
    ASSIGN_OR_RETURN(
        std::vector<int16_t> samples,
        (is_deep_ ? ReadDeepSoundChunk : ReadSoundChunk)(
            record, channels_, size / frame_bytes, SoundNumbers::kExact));
    values_.Restore(samples);
    std::vector<uint8_t> bytes;
    bytes.reserve(size);
    for (int16_t sample : samples) {
      auto bits = static_cast<uint16_t>(sample);
      bytes.push_back(static_cast<uint8_t>(bits & 0xFF));
      bytes.push_back(static_cast<uint8_t>(bits >> 8));
    }
    return bytes;
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
  size_t channels_;
  SoundValues values_;
  const bool is_deep_;
};

class SoundMaker : public Function {
 public:
  explicit SoundMaker(bool is_deep) : is_deep_(is_deep) {}

  std::string_view name() const override {
    return is_deep_ ? "sound-deep" : "sound";
  }
  bool is_deep() const override { return is_deep_; }
  uint32_t version() const override { return 2; }
  bool keeps_work() const override { return true; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) return Damaged();
    // A record has all that sound is made from, so there are no contents.
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> nothing, Join({}));
    ASSIGN_OR_RETURN(std::shared_ptr<const ChunkTable> table,
                     ChunkTable::Open(nothing, std::move(inputs[0])));
    Decoder decoder = {.left = table->file_record()};
    uint64_t channels = decoder.ShortNumber();
    std::string_view values = decoder.Text();
    if (!decoder.ok || !decoder.left.empty() || channels == 0 ||
        channels > kMostSoundChannels) {
      return Damaged();
    }
    return RebuiltChunks(
        table,
        std::make_unique<SoundRebuilder>(table, channels,
                                         SoundValues::Read(values), is_deep_),
        kept_);
  }

 private:
  const bool is_deep_;
  // Some chunks of a CD, or the last one of the deep archive.
  std::shared_ptr<SharedBlocks> kept_ =
      std::make_shared<SharedBlocks>(uint64_t{32} << 20);
};

}  // namespace

std::shared_ptr<const Function> SoundFunction() {
  return std::make_shared<SoundMaker>(/*is_deep=*/false);
}

std::shared_ptr<const Function> DeepSoundFunction() {
  return std::make_shared<SoundMaker>(/*is_deep=*/true);
}

}  // namespace refold
