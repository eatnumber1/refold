// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/adpcm_model.h"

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
#include "refold/exact_float.h"
#include "refold/mixing_coder.h"
#include "refold/sound_channel.h"
#include "refold/sound_model.h"
#include "refold/sound_step.h"

namespace refold {
namespace {

// Of the last sample and of the one before it, in 64ths.
struct Filter {
  int32_t last = 0;
  int32_t before = 0;
};
constexpr std::array<Filter, 5> kFilters = {
    {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}}};

// The first byte of a frame.
struct Header {
  explicit Header(uint8_t byte)
      : filter(std::min<uint32_t>(byte >> 4, kFilters.size() - 1)),
        step_bits(12 - std::min(byte & 0xFU, 12U)) {}

  uint32_t filter;
  // One more in a number is 2^step_bits more in the sample.
  uint32_t step_bits;
};

// After a frame with this flag another sound begins, from silence.
constexpr uint8_t kIsLast = 1;

constexpr uint32_t kNumberBits = 4;
constexpr int32_t kLeastNumber = -8;

// Codes the frames, as MixingCoder does its bits: what is given is written, or
// what was written is given.
template <class Numbers>
class FrameCoder {
 public:
  FrameCoder(MixingCoder &coder, size_t frames)
      : coder_(coder), values_(kMargin + frames * kAdpcmFrameSamples) {}

  void Code(std::span<uint8_t, kAdpcmFrameBytes> frame) {
    CodeHeader(frame[0]);
    CodeFlags(frame[1]);
    Header header(frame[0]);
    most_ = 0;
    for (size_t i = 0; i < kAdpcmFrameSamples; ++i) {
      uint8_t &both = frame[2 + i / 2];
      uint32_t shift = i % 2 * kNumberBits;
      uint32_t number = CodeNumber(header, i, both >> shift & 0xFU);
      both = static_cast<uint8_t>((both & ~(0xFU << shift)) | number << shift);
    }
    if ((frame[1] & kIsLast) != 0) last_ = before_ = 0;
  }

 private:
  using Double = Numbers::Double;

  // Before the first sample there is silence.
  static constexpr size_t kOwn = 16;
  static constexpr uint32_t kKeep = 0;
  static constexpr size_t kMargin = kOwn;
  static constexpr size_t kContexts = 9;
  // The choices of a number are numbered from 1 to 15. These come after them.
  enum Kind : uint32_t { kFirstNumber = 0, kHeader = 16, kFlags = 24 };

  // How large the errors were of late, as eighths of an octave of a step.
  uint32_t ScaleOf(size_t rate, const Header &header) const {
    uint32_t scale = SoundScaleOf(errors_[rate].value()) + kLeastScale;
    uint32_t step = 8 * header.step_bits;
    return std::min(scale > step ? scale - step : 0, kScales - 1);
  }
  static constexpr uint32_t kLeastScale = 24;
  static constexpr uint32_t kScales = 128;

  void CodeByte(uint8_t &byte, uint32_t kind, std::span<uint32_t> contexts) {
    uint32_t node = 1;
    for (uint32_t i = 8; i > 0; --i) {
      std::array<uint32_t, 4> all;
      for (size_t j = 0; j < contexts.size(); ++j) {
        all[j] = contexts[j] << 8 | node;
      }
      bool bit = coder_.Bit((byte >> (i - 1) & 1) != 0, kind + 8 - i, 0,
                            std::span(all).first(contexts.size()));
      node = node << 1 | (bit ? 1 : 0);
    }
    byte = static_cast<uint8_t>(node);
  }
  void CodeHeader(uint8_t &byte) {
    uint32_t late = SoundScaleOf(errors_[1].value());
    uint32_t later = SoundScaleOf(errors_[2].value());
    std::array<uint32_t, 4> contexts = {headers_ & 0xFF, headers_ & 0xFFFF,
                                        late / 2 << 4 | (headers_ >> 4 & 0xF),
                                        later / 4 << 8 | (headers_ & 0xFF)};
    CodeByte(byte, kHeader, contexts);
    headers_ = headers_ << 8 | byte;
  }
  void CodeFlags(uint8_t &byte) {
    std::array<uint32_t, 2> contexts = {flags_ & 0xFF, flags_ & 0xFFFF};
    CodeByte(byte, kFlags, contexts);
    flags_ = flags_ << 8 | byte;
  }

  uint32_t CodeNumber(const Header &header, size_t index, uint32_t number) {
    SoundGuess guess =
        channel_.Foresee(values_, {}, at_, /*matches=*/SoundMatches{});
    int32_t foreseen = (last_ * kFilters[header.filter].last +
                        before_ * kFilters[header.filter].before + 32) >>
                       6;
    // The number that would make what was guessed, in 16ths.
    constexpr int32_t kPart = 16;
    int32_t away = std::clamp(
        (guess.quarters() - 4 * foreseen) * (kPart / 4) >> header.step_bits,
        -10 * kPart, 10 * kPart);
    auto place = static_cast<uint32_t>(away + 10 * kPart);
    std::array<uint32_t, 4> scales;
    for (size_t i = 0; i < scales.size(); ++i) scales[i] = ScaleOf(i, header);
    auto frame_place = static_cast<uint32_t>(index);
    const std::array<uint32_t, kContexts> contexts = {
        (place + 2) / 4 << 7 | scales[1],
        (place + 1) / 2 << 7 | scales[1] / 3,
        (place + 4) / 8 << 12 | scales[0] / 4 << 6 | scales[2] / 4,
        (place + 2) / 4 << 7 | scales[2],
        (place + 4) / 8 << 8 | header.step_bits << 4 | header.filter,
        (place + 2) / 4 << 12 | last_miss_ << 6 | scales[1] / 6,
        (place + 4) / 8 << 12 | most_ << 8 | frame_place / 2 << 4 |
            scales[1] / 12,
        (place + 4) / 8 << 14 | scales[1] / 4 << 7 | scales[3] / 4,
        scales[0],
    };
    std::array<uint32_t, kContexts> rows;
    for (uint32_t i = 0; i < kContexts; ++i) {
      rows[i] = coder_.Row(kFirstNumber, i, contexts[i]);
    }
    uint32_t set = std::min(scales[1] / 6, MixingCoder::kSets - 1);
    // From the lowest number, -8, on.
    uint32_t value = number ^ 8;
    uint32_t node = 1;
    for (uint32_t i = kNumberBits; i > 0; --i) {
      std::array<uint32_t, kContexts> cells;
      for (size_t j = 0; j < kContexts; ++j) cells[j] = rows[j] + node;
      bool bit = coder_.BitAt((value >> (i - 1) & 1) != 0, kFirstNumber + node,
                              set, cells);
      node = node << 1 | (bit ? 1 : 0);
    }
    value = node & 0xF;
    int32_t wrong = static_cast<int32_t>(value) + kLeastNumber;
    int32_t sample = std::clamp(foreseen + wrong * (1 << header.step_bits),
                                kLeastSound, kMostSound);
    most_ = std::max(most_, static_cast<uint32_t>(wrong < 0 ? -wrong : wrong));
    last_miss_ = static_cast<uint32_t>(
        std::clamp((wrong * kPart - away) / 4, -31, 31) + 32);
    uint32_t error = guess.ErrorOf(sample);
    for (SoundError &one : errors_) one.Learn(error);
    Double heard = Double(FromWhole<typename Numbers::Float>(sample)) *
                   Double(1.0 / kSoundUnit);
    values_[at_++] = heard;
    channel_.Learn(heard);
    before_ = last_;
    last_ = sample;
    return value ^ 8;
  }

  MixingCoder &coder_;
  SoundChannel<Numbers, kOwn, /*kHasMatches=*/false> channel_{
      /*has_other=*/false, /*keep=*/kKeep};
  std::vector<Double> values_;
  size_t at_ = kMargin;
  int32_t last_ = 0;
  int32_t before_ = 0;
  std::array<SoundError, 4> errors_ = {
      SoundError(kSoundErrorRates[0]), SoundError(kSoundErrorRates[1]),
      SoundError(kSoundErrorRates[2]), SoundError(kSoundErrorRates[3])};
  // The largest number of the frame so far, and how far the last one was from
  // what was foreseen.
  uint32_t most_ = 0;
  uint32_t last_miss_ = 0;
  // Those of the last frames, the last in the lowest byte.
  uint32_t headers_ = 0;
  uint32_t flags_ = 0;
};

template <class Numbers>
void Run(MixingCoder &coder, std::span<uint8_t> frames) {
  auto all = std::make_unique<FrameCoder<Numbers>>(
      coder, frames.size() / kAdpcmFrameBytes);
  for (; !frames.empty(); frames = frames.subspan(kAdpcmFrameBytes)) {
    all->Code(frames.first<kAdpcmFrameBytes>());
  }
}

absl::Status RunWith(SoundNumbers numbers, MixingCoder &coder,
                     std::span<uint8_t> frames) {
  if (frames.size() % kAdpcmFrameBytes != 0 ||
      frames.size() / kAdpcmFrameBytes > kMostAdpcmFrames) {
    return absl::InvalidArgumentError("No frames of sound that can be stored");
  }
  if (numbers == SoundNumbers::kSoft) {
    Run<SoftSoundNumbers>(coder, frames);
    return absl::OkStatus();
  }
  if (!HasExactFloats()) {
    return absl::FailedPreconditionError(
        "This processor's floating point is not set as it has to be");
  }
  Run<ExactSoundNumbers>(coder, frames);
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::string> WriteAdpcmChunk(std::span<const uint8_t> frames,
                                            SoundNumbers numbers) {
  MixingCoder coder;
  absl::FixedArray<uint8_t> copy(frames.begin(), frames.end());
  RETURN_IF_ERROR(RunWith(numbers, coder, std::span<uint8_t>(copy)));
  std::vector<uint8_t> bytes = coder.Finish();
  return std::string(bytes.begin(), bytes.end());
}

absl::StatusOr<std::vector<uint8_t>> ReadAdpcmChunk(std::string_view chunk,
                                                    size_t count,
                                                    SoundNumbers numbers) {
  if (count > kMostAdpcmFrames) {
    return absl::DataLossError("A damaged chunk of sound");
  }
  MixingCoder coder(bedrock::BlobOf(chunk));
  std::vector<uint8_t> frames;
  frames.resize(count * kAdpcmFrameBytes);
  RETURN_IF_ERROR(RunWith(numbers, coder, frames));
  return frames;
}

}  // namespace refold
