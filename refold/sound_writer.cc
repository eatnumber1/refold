// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_writer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/missing_values.h"
#include "refold/sound_deep_model.h"
#include "refold/sound_matches.h"
#include "refold/sound_model.h"
#include "refold/sound_pack.h"
#include "refold/sound_values.h"

namespace refold {
namespace {

std::vector<int16_t> SamplesOf(std::span<const uint8_t> bytes) {
  std::vector<int16_t> samples(bytes.size() / kSoundSampleBytes);
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = static_cast<int16_t>(bytes[2 * i] | bytes[2 * i + 1] << 8);
  }
  return samples;
}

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

}  // namespace refold
