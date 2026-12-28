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
#include "refold/adpcm_channel.h"
#include "refold/exact_float.h"
#include "refold/mixing_coder.h"
#include "refold/sound_channel.h"
#include "refold/sound_model.h"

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

// Codes the frames, as MixingCoder does its bits: what is given is written, or
// what was written is given.
template <class Numbers>
class FrameCoder {
 public:
  FrameCoder(MixingCoder &coder, size_t frames)
      : coder_(coder),
        channel_(coder, frames * kAdpcmFrameSamples, /*has_other=*/false) {}

  void Code(std::span<uint8_t, kAdpcmFrameBytes> frame) {
    CodeHeader(frame[0]);
    CodeFlags(frame[1]);
    Header header(frame[0]);
    channel_.Begin(
        {.step = 1 << header.step_bits,
         .step_scale = static_cast<int32_t>(8 * header.step_bits) - kLeastScale,
         .kind = header.step_bits << 4 | header.filter});
    const Filter &filter = kFilters[header.filter];
    for (size_t i = 0; i < kAdpcmFrameSamples; ++i) {
      uint8_t &both = frame[2 + i / 2];
      uint32_t shift = i % 2 * 4;
      int32_t foreseen =
          (last_ * filter.last + before_ * filter.before + 32) >> 6;
      uint32_t number = channel_.Code(both >> shift & 0xFU, i, foreseen);
      both = static_cast<uint8_t>((both & ~(0xFU << shift)) | number << shift);
      before_ = last_;
      last_ = channel_.last();
    }
    if ((frame[1] & kIsLast) != 0) last_ = before_ = 0;
  }

 private:
  enum Kind : uint32_t { kHeader = kAdpcmNumberKinds, kFlags = kHeader + 8 };
  static constexpr int32_t kLeastScale = 24;

  void CodeHeader(uint8_t &byte) {
    uint32_t late = channel_.LateScale(1);
    uint32_t later = channel_.LateScale(2);
    const std::array<uint32_t, 4> contexts = {
        headers_ & 0xFF, headers_ & 0xFFFF,
        late / 2 << 4 | (headers_ >> 4 & 0xF),
        later / 4 << 8 | (headers_ & 0xFF)};
    CodeAdpcmByte(coder_, byte, kHeader, contexts);
    headers_ = headers_ << 8 | byte;
  }
  void CodeFlags(uint8_t &byte) {
    const std::array<uint32_t, 2> contexts = {flags_ & 0xFF, flags_ & 0xFFFF};
    CodeAdpcmByte(coder_, byte, kFlags, contexts);
    flags_ = flags_ << 8 | byte;
  }

  MixingCoder &coder_;
  AdpcmChannel<Numbers> channel_;
  int32_t last_ = 0;
  int32_t before_ = 0;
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
