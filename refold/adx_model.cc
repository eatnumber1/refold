// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adx_model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/adpcm_channel.h"
#include "refold/exact_float.h"
#include "refold/mixing_coder.h"
#include "refold/sound_channel.h"
#include "refold/sound_model.h"

namespace refold {
namespace {

// Codes the next frame of each channel, as MixingCoder does its bits: what is
// given is written, or what was written is given.
template <class Numbers>
class FramesCoder {
 public:
  FramesCoder(const AdxFormat &format, MixingCoder &coder, size_t frames)
      : format_(format), coder_(coder) {
    channels_.reserve(format.channels);
    for (uint32_t i = 0; i < format.channels; ++i) {
      channels_.emplace_back(coder, frames * kAdxFrameSamples,
                             /*has_other=*/format.channels == 2);
    }
  }

  void Code(std::span<uint8_t> frames) {
    for (size_t i = 0; i < channels_.size(); ++i) {
      CodeStep(channels_[i], frames.subspan(i * kAdxFrameBytes).first<2>(),
               i == 0 ? nullptr : &channels_[0]);
    }
    for (size_t i = 0; i < kAdxFrameSamples; ++i) {
      for (size_t j = 0; j < channels_.size(); ++j) {
        Channel &channel = channels_[j];
        uint8_t &both = frames[j * kAdxFrameBytes + 2 + i / 2];
        uint32_t shift = i % 2 == 0 ? 4 : 0;
        // Any filter may be asked for, and the sums of some need more bits.
        auto foreseen =
            static_cast<int32_t>((int64_t{channel.last} * format_.last +
                                  int64_t{channel.before} * format_.before) >>
                                 12);
        uint32_t number = channel.numbers.Code(
            both >> shift & 0xFU, i, foreseen,
            channels_.size() == 2 ? &channels_[1 - j].numbers : nullptr, j);
        both =
            static_cast<uint8_t>((both & ~(0xFU << shift)) | number << shift);
        channel.before = channel.last;
        channel.last = channel.numbers.last();
      }
    }
  }

 private:
  enum Kind : uint32_t { kHigh = kAdpcmNumberKinds, kLow = kHigh + 8 };

  struct Channel {
    Channel(MixingCoder &coder, size_t samples, bool has_other)
        : numbers(coder, samples, has_other) {}

    AdpcmChannel<Numbers> numbers;
    int32_t last = 0;
    int32_t before = 0;
    // The bytes of its last step.
    uint32_t high = 0;
    uint32_t low = 0;
  };

  // `first` is the channel whose step is known already.
  void CodeStep(Channel &channel, std::span<uint8_t, 2> bytes,
                const Channel *first) {
    uint8_t &high = bytes[0];
    uint8_t &low = bytes[1];
    uint32_t late = channel.numbers.LateScale(1);
    uint32_t later = channel.numbers.LateScale(2);
    uint32_t of_first = first == nullptr ? 0 : first->high + 1;
    const std::array<uint32_t, 4> of_high = {channel.high, late,
                                             later << 8 | late / 4,
                                             of_first << 8 | channel.high};
    CodeAdpcmByte(coder_, high, kHigh, of_high);
    const std::array<uint32_t, 4> of_low = {
        high, uint32_t{high} << 8 | channel.low, uint32_t{high} << 8 | late,
        uint32_t{high} << 8 | channel.high};
    CodeAdpcmByte(coder_, low, kLow, of_low);
    channel.high = high;
    channel.low = low;
    int32_t step = (high << 8 | low) + 1;
    uint32_t scale = SoundScaleOf(4 * static_cast<uint32_t>(step));
    channel.numbers.Begin(
        {.step = step,
         .step_scale = static_cast<int32_t>(scale) - kLeastScale,
         .kind = scale / 4});
  }
  static constexpr int32_t kLeastScale = 64;

  const AdxFormat format_;
  MixingCoder &coder_;
  std::vector<Channel> channels_;
};

template <class Numbers>
void Run(const AdxFormat &format, MixingCoder &coder,
         std::span<uint8_t> frames) {
  size_t together = format.channels * kAdxFrameBytes;
  auto all = std::make_unique<FramesCoder<Numbers>>(format, coder,
                                                    frames.size() / together);
  for (; !frames.empty(); frames = frames.subspan(together)) {
    all->Code(frames.first(together));
  }
}

absl::Status RunWith(const AdxFormat &format, SoundNumbers numbers,
                     MixingCoder &coder, std::span<uint8_t> frames) {
  if (format.channels == 0 || format.channels > kMostSoundChannels ||
      frames.size() % (format.channels * kAdxFrameBytes) != 0 ||
      frames.size() / kAdxFrameBytes > kMostAdxFrames) {
    return absl::InvalidArgumentError("No frames of sound that can be stored");
  }
  if (numbers == SoundNumbers::kSoft) {
    Run<SoftSoundNumbers>(format, coder, frames);
    return absl::OkStatus();
  }
  if (!HasExactFloats()) {
    return absl::FailedPreconditionError(
        "This processor's floating point is not set as it has to be");
  }
  Run<ExactSoundNumbers>(format, coder, frames);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::string> WriteAdxChunk(const AdxFormat &format,
                                          std::span<const uint8_t> frames,
                                          SoundNumbers numbers) {
  MixingCoder coder;
  absl::FixedArray<uint8_t> copy(frames.begin(), frames.end());
  RETURN_IF_ERROR(RunWith(format, numbers, coder, std::span<uint8_t>(copy)));
  std::vector<uint8_t> bytes = coder.Finish();
  return std::string(bytes.begin(), bytes.end());
}

absl::StatusOr<std::vector<uint8_t>> ReadAdxChunk(const AdxFormat &format,
                                                  std::string_view chunk,
                                                  size_t count,
                                                  SoundNumbers numbers) {
  if (count > kMostAdxFrames) {
    return absl::DataLossError("A damaged chunk of sound");
  }
  MixingCoder coder(bedrock::BlobOf(chunk));
  std::vector<uint8_t> frames;
  frames.resize(count * kAdxFrameBytes);
  RETURN_IF_ERROR(RunWith(format, numbers, coder, frames));
  return frames;
}

}  // namespace refold
