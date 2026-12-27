// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_filters.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "refold/rar3_filter_steps.h"

namespace refold {
namespace {

constexpr size_t kColours = 3;
int Signed(uint8_t byte) { return static_cast<int8_t>(byte); }

void MoveCalls(std::span<uint8_t> data, bool jumps, uint32_t offset,
               bool undo) {
  size_t i = 0;
  while (data.size() - i >= 5) {
    uint8_t opcode = data[i++];
    if (opcode != 0xE8 && !(jumps && opcode == 0xE9)) continue;
    uint32_t place = offset + static_cast<uint32_t>(i);
    std::span<uint8_t, 4> field = data.subspan(i).first<4>();
    uint32_t number = LoadRar3Field(field);
    StoreRar3Field(field, undo ? UndoRar3Call(number, place)
                               : ApplyRar3Call(number, place));
    i += 4;
  }
}

void MoveItanium(std::span<uint8_t> data, uint32_t offset, bool undo) {
  uint32_t bundle = offset / kRar3Bundle;
  for (size_t i = 0; data.size() - i > 21; i += kRar3Bundle, ++bundle) {
    MoveRar3Bundle(data.subspan(i).first<kRar3Bundle>(), bundle, undo);
  }
}

// The filters below go over the bytes of each channel in turn, both ways, and
// have what is packed one after another.

class DeltaPredictor {
 public:
  uint8_t Predict() const { return last_; }
  void Update(uint8_t /*predicted*/, uint8_t value) { last_ = value; }

 private:
  uint8_t last_ = 0;
};

std::vector<uint8_t> Delta(std::span<const uint8_t> data, uint32_t channels,
                           bool undo) {
  std::vector<uint8_t> out(data.size());
  size_t packed = 0;
  for (size_t channel = 0; channel < std::min<size_t>(channels, out.size());
       ++channel) {
    DeltaPredictor predictor;
    for (size_t i = channel; i < out.size(); i += channels, ++packed) {
      out[undo ? i : packed] =
          MoveRar3Byte(predictor, data[undo ? packed : i], undo);
    }
  }
  return out;
}

// Foresees the bytes of one colour of an image, each from the one before it and
// those above, as in PNG's Paeth filter.
class RgbPredictor {
 public:
  // `pixels` has the colours before this one, and zeros. `up` is how far a line
  // is without its first pixel.
  RgbPredictor(std::span<uint8_t> pixels, size_t colour, size_t up)
      : pixels_(pixels), i_(colour), up_(up) {}

  uint8_t Predict() const {
    if (i_ < up_ + kColours) return left_;
    int left = left_;
    int above = pixels_[i_ - up_];
    int corner = pixels_[i_ - up_ - kColours];
    int sum = left + above - corner;
    int from_left = std::abs(sum - left);
    int from_above = std::abs(sum - above);
    int from_corner = std::abs(sum - corner);
    if (from_left <= from_above && from_left <= from_corner) return left_;
    return static_cast<uint8_t>(from_above <= from_corner ? above : corner);
  }
  void Update(uint8_t /*predicted*/, uint8_t value) {
    pixels_[i_] = value;
    left_ = value;
    i_ += kColours;
  }

 private:
  std::span<uint8_t> pixels_;
  size_t i_;
  size_t up_;
  uint8_t left_ = 0;
};

// Green stays as it is.
void MoveGreen(std::span<uint8_t> pixels, uint32_t red, bool undo) {
  for (size_t i = red; i + 2 < pixels.size(); i += kColours) {
    pixels[i] = MoveRar3Colour(pixels[i], pixels[i + 1], undo);
    pixels[i + 2] = MoveRar3Colour(pixels[i + 2], pixels[i + 1], undo);
  }
}

std::vector<uint8_t> Rgb(std::span<const uint8_t> data, uint32_t stride,
                         uint32_t red, bool undo) {
  std::vector<uint8_t> in(data.begin(), data.end());
  if (!undo) MoveGreen(in, red, undo);
  std::vector<uint8_t> pixels(in.size());
  std::vector<uint8_t> packed;
  packed.reserve(in.size());
  size_t up = static_cast<size_t>(stride) - kColours;
  size_t from = 0;
  for (size_t colour = 0; colour < std::min(kColours, in.size()); ++colour) {
    RgbPredictor predictor(pixels, colour, up);
    for (size_t i = colour; i < in.size(); i += kColours, ++from) {
      packed.push_back(MoveRar3Byte(predictor, in[undo ? from : i], undo));
    }
  }
  if (!undo) return packed;
  MoveGreen(pixels, red, undo);
  return pixels;
}

// Foresees the bytes of one channel of sound.
class AudioPredictor {
 public:
  uint8_t Predict() {
    steps_[2] = steps_[1];
    steps_[1] = last_step_ - steps_[0];
    steps_[0] = last_step_;
    int sum = 8 * last_;
    for (size_t j = 0; j < 3; ++j) sum += weights_[j] * steps_[j];
    return static_cast<uint8_t>(sum >> 3);
  }

  void Update(uint8_t predicted, uint8_t value) {
    constexpr int kMostWeight = 16;
    constexpr uint32_t kPeriod = 32;
    last_step_ = Signed(static_cast<uint8_t>(value - last_));
    last_ = value;
    int error = Signed(static_cast<uint8_t>(predicted - value)) * 8;
    errors_[0] += static_cast<uint32_t>(std::abs(error));
    for (size_t j = 0; j < 3; ++j) {
      errors_[2 * j + 1] += static_cast<uint32_t>(std::abs(error - steps_[j]));
      errors_[2 * j + 2] += static_cast<uint32_t>(std::abs(error + steps_[j]));
    }
    if (count_++ % kPeriod != 0) return;
    auto best = static_cast<size_t>(
        std::distance(errors_.begin(), std::ranges::min_element(errors_)));
    errors_ = {};
    if (best == 0) return;
    int &weight = weights_[(best - 1) / 2];
    if (best % 2 == 1) {
      if (weight >= -kMostWeight) --weight;
    } else if (weight < kMostWeight) {
      ++weight;
    }
  }

 private:
  // The last differences, what they weigh, and how far off the prediction would
  // have been with each weight one less or one more.
  std::array<int, 3> steps_ = {};
  std::array<int, 3> weights_ = {};
  std::array<uint32_t, 7> errors_ = {};
  int last_ = 0;
  int last_step_ = 0;
  uint32_t count_ = 0;
};

std::vector<uint8_t> Audio(std::span<const uint8_t> data, uint32_t channels,
                           bool undo) {
  std::vector<uint8_t> out(data.size());
  size_t packed = 0;
  for (size_t channel = 0; channel < std::min<size_t>(channels, out.size());
       ++channel) {
    AudioPredictor predictor;
    for (size_t i = channel; i < out.size(); i += channels, ++packed) {
      out[undo ? i : packed] =
          MoveRar3Byte(predictor, data[undo ? packed : i], undo);
    }
  }
  return out;
}

// Undoes the filter, or does it.
void Move(const Rar3FilterUse &filter, uint32_t offset, bool undo,
          std::vector<uint8_t> &data) {
  switch (filter.kind) {
    case Rar3FilterKind::kE8:
      MoveCalls(data, /*jumps=*/false, offset, undo);
      break;
    case Rar3FilterKind::kE8E9:
      MoveCalls(data, /*jumps=*/true, offset, undo);
      break;
    case Rar3FilterKind::kItanium:
      MoveItanium(data, offset, undo);
      break;
    case Rar3FilterKind::kDelta:
      data = Delta(data, filter.registers[0], undo);
      break;
    case Rar3FilterKind::kRgb:
      data = Rgb(data, filter.registers[0], filter.registers[1], undo);
      break;
    case Rar3FilterKind::kAudio:
      data = Audio(data, filter.registers[0], undo);
      break;
  }
}

}  // namespace

void UndoRarFilter(const Rar3FilterUse &filter, uint32_t offset,
                   std::vector<uint8_t> &data) {
  Move(filter, offset, /*undo=*/true, data);
}

void ApplyRarFilter(const Rar3FilterUse &filter, uint32_t offset,
                    std::vector<uint8_t> &data) {
  Move(filter, offset, /*undo=*/false, data);
}

}  // namespace refold
