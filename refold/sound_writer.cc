// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_writer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "refold/chunk_table.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/in_order.h"
#include "refold/missing_values.h"
#include "refold/sound_deep_model.h"
#include "refold/sound_matches.h"
#include "refold/sound_model.h"
#include "refold/sound_pack.h"
#include "refold/sound_values.h"
#include "ringwork/co.h"

namespace refold {
namespace {

std::vector<int16_t> SamplesOf(std::span<const uint8_t> bytes) {
  std::vector<int16_t> samples(bytes.size() / kSoundSampleBytes);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = static_cast<int16_t>(bytes[2 * i] | bytes[2 * i + 1] << 8);
  }
  return samples;
}

// About what a chunk takes while it is packed, by the most that its model has.
constexpr uint64_t kMemory = uint64_t{60} << 20;
// The same for a deep one.
constexpr uint64_t kDeepMemory = uint64_t{500} << 20;

absl::StatusOr<std::string> RecordOf(std::span<const uint8_t> bytes,
                                     size_t channels, const SoundValues &values,
                                     bool is_deep) {
  std::vector<int16_t> samples = SamplesOf(bytes);
  values.Number(samples);
  ASSIGN_OR_RETURN(SoundSettings settings, FitSound(channels, samples));
  return (is_deep ? WriteDeepSoundChunk : WriteSoundChunk)(
      settings, channels, samples, SoundNumbers::kExact);
}

// For PackInOrder. Chunks have nothing to do with each other.
class SoundPacker {
 public:
  struct Part {
    std::vector<uint8_t> bytes;
    absl::StatusOr<std::string> record;
  };

  SoundPacker(Computing &computing, const SoundPackOptions &options,
              const Bytes &sound, size_t channels, const SoundValues &values,
              const bedrock::FileDescriptor &out)
      : computing_(computing),
        options_(options),
        sound_(sound),
        channels_(channels),
        values_(values),
        table_(out) {}

  absl::StatusOr<std::optional<Part>> Read() {
    if (offset_ == sound_.size()) return std::nullopt;
    uint64_t frame_bytes = channels_ * kSoundSampleBytes;
    uint64_t frames = (sound_.size() - offset_) / frame_bytes;
    if (frames > options_.chunk_frames + (options_.chunk_frames / 2)) {
      frames = options_.chunk_frames;
    }
    Part part;
    part.bytes.resize(frames * frame_bytes);
    RETURN_IF_ERROR(sound_.ReadAt(offset_, part.bytes));
    offset_ += part.bytes.size();
    return part;
  }

  co::Co<absl::Status> Pack(Part &part) {
    co_return co_await computing_.Pack(
        options_.is_deep ? kDeepMemory : kMemory, [&] {
          part.record =
              RecordOf(part.bytes, channels_, values_, options_.is_deep);
        });
  }

  absl::Status Write(Part &part) {
    RETURN_IF_ERROR(part.record.status());
    return table_.Add(0, 0, part.bytes, *part.record);
  }

  // After the last chunk.
  absl::Status Finish(std::string_view file_record) {
    return table_.Finish(file_record).status();
  }

 private:
  Computing &computing_;
  const SoundPackOptions &options_;
  const Bytes &sound_;
  const size_t channels_;
  const SoundValues &values_;
  uint64_t offset_ = 0;
  ChunkTableWriter table_;
};

}  // namespace

absl::StatusOr<bool> WriteSound(Computing &computing,
                                const SoundPackOptions &options,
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

  SoundPacker packer(computing, options, sound, channels, values, out);
  RETURN_IF_ERROR(PackInOrder(
      computing, computing.PartsAtOnce(options.is_deep ? kDeepMemory : kMemory),
      packer));
  std::string file_record;
  AppendShortNumber(file_record, channels);
  AppendText(file_record, values.Write());
  RETURN_IF_ERROR(packer.Finish(file_record));
  return true;
}

}  // namespace refold
