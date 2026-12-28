// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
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
#include "refold/missing_values.h"
#include "refold/shared_blocks.h"
#include "refold/sound_deep_model.h"
#include "refold/sound_matches.h"
#include "refold/sound_model.h"
#include "refold/sound_values.h"

namespace refold {
namespace {

absl::Status Damaged() {
  return absl::DataLossError("A damaged record of sound");
}

std::vector<int16_t> SamplesOf(std::span<const uint8_t> bytes) {
  std::vector<int16_t> samples(bytes.size() / kSoundSampleBytes);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = static_cast<int16_t>(bytes[2 * i] | bytes[2 * i + 1] << 8);
  }
  return samples;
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
    uint64_t size = table_->chunks()[index].packed_size;
    if (size % frame_bytes != 0) return Damaged();
    ASSIGN_OR_RETURN(std::string record, table_->RecordOf(index));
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
  uint32_t version() const override { return 1; }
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

struct Part {
  std::vector<uint8_t> bytes;
  absl::StatusOr<std::string> record;
};

absl::StatusOr<std::string> RecordOf(std::span<const uint8_t> bytes,
                                     size_t channels, const SoundValues &values,
                                     bool is_deep) {
  std::vector<int16_t> samples = SamplesOf(bytes);
  values.Number(samples);
  ASSIGN_OR_RETURN(SoundSettings settings, FitSound(channels, samples));
  return (is_deep ? WriteDeepSoundChunk : WriteSoundChunk)(
      settings, channels, samples, SoundNumbers::kExact);
}

}  // namespace

absl::StatusOr<bool> WriteSound(const SoundPackOptions &options,
                                const Bytes &sound, size_t channels,
                                const bedrock::FileDescriptor &out) {
  uint64_t frame_bytes = uint64_t{channels} * kSoundSampleBytes;
  if (channels == 0 || channels > kMostSoundChannels || sound.size() == 0 ||
      sound.size() % frame_bytes != 0 || options.chunk_frames == 0 ||
      options.chunk_frames > kMostSoundFrames / 2) {
    return false;
  }
  std::vector<uint64_t> counts(SoundValues::Used().size());
  constexpr uint64_t kReadBytes = uint64_t{1} << 20;
  for (uint64_t offset = 0; offset < sound.size(); offset += kReadBytes) {
    std::vector<uint8_t> bytes(std::min(kReadBytes, sound.size() - offset));
    RETURN_IF_ERROR(sound.ReadAt(offset, bytes));
    for (int16_t sample : SamplesOf(bytes)) {
      ++counts[SoundValues::PlaceOf(sample)];
    }
  }
  SoundValues::Used used;
  for (size_t i = 0; i < counts.size(); ++i) used[i] = counts[i] != 0;
  if (BitsOfMissingValues(counts) <=
      8 * static_cast<double>(SoundValues(used).Write().size())) {
    // Then each value is its own number.
    used.set();
  }
  SoundValues values(used);

  // Chunks have nothing to do with each other, and each takes long.
  // Each of the deep archive's takes up to some 500 MB.
  size_t workers = std::clamp(std::thread::hardware_concurrency(), 1U,
                              options.is_deep ? 4U : 16U);
  ChunkTableWriter table(out);
  for (uint64_t offset = 0; offset < sound.size();) {
    std::vector<Part> parts;
    while (parts.size() < workers && offset < sound.size()) {
      uint64_t frames = (sound.size() - offset) / frame_bytes;
      if (frames > options.chunk_frames + options.chunk_frames / 2) {
        frames = options.chunk_frames;
      }
      Part &part = parts.emplace_back();
      part.bytes.resize(frames * frame_bytes);
      RETURN_IF_ERROR(sound.ReadAt(offset, part.bytes));
      offset += part.bytes.size();
    }
    std::vector<std::thread> threads;
    for (Part &part : parts) {
      threads.emplace_back([&part, &values, &options, channels] {
        part.record = RecordOf(part.bytes, channels, values, options.is_deep);
      });
    }
    for (std::thread &thread : threads) thread.join();
    for (Part &part : parts) {
      RETURN_IF_ERROR(part.record.status());
      RETURN_IF_ERROR(table.Add(0, 0, part.bytes, *part.record));
    }
  }
  std::string file_record;
  AppendShortNumber(file_record, channels);
  AppendText(file_record, values.Write());
  RETURN_IF_ERROR(table.Finish(file_record).status());
  return true;
}

std::shared_ptr<const Function> SoundFunction() {
  return std::make_shared<SoundMaker>(/*is_deep=*/false);
}

std::shared_ptr<const Function> DeepSoundFunction() {
  return std::make_shared<SoundMaker>(/*is_deep=*/true);
}

}  // namespace refold
