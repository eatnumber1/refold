// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_filters.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

namespace refold {
namespace {

uint32_t Load32(std::span<const uint8_t> bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 |
         uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

void Store32(std::span<uint8_t> bytes, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) {
    bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  }
}

int Signed(uint8_t byte) { return static_cast<int8_t>(byte); }

}  // namespace

void UndoRarE8(std::span<uint8_t> data, bool jumps, uint32_t offset) {
  constexpr uint32_t kFileSize = 1U << 24;
  constexpr uint32_t kNegative = 1U << 31;
  size_t i = 0;
  while (data.size() - i >= 5) {
    uint8_t opcode = data[i++];
    if (opcode != 0xE8 && !(jumps && opcode == 0xE9)) continue;
    uint32_t place = offset + static_cast<uint32_t>(i);
    std::span<uint8_t> field = data.subspan(i, 4);
    uint32_t address = Load32(field);
    if ((address & kNegative) != 0) {
      if (((address + place) & kNegative) == 0) {
        Store32(field, address + kFileSize);
      }
    } else if (address < kFileSize) {
      Store32(field, address - place);
    }
    i += 4;
  }
}

void UndoRarItanium(std::span<uint8_t> data, uint32_t offset) {
  // Which of the three instructions of a bundle can be branches, by its
  // template.
  constexpr std::array<uint8_t, 16> kSlots = {4, 4, 6, 6, 0, 0, 7, 7,
                                              4, 4, 0, 0, 4, 4, 0, 0};
  constexpr size_t kBundle = 16;
  constexpr size_t kSlotBits = 41;
  constexpr uint32_t kFieldMask = (1U << 20) - 1;
  uint32_t bundle = offset / kBundle;
  for (size_t i = 0; data.size() - i > 21; i += kBundle, ++bundle) {
    int type = (data[i] & 0x1F) - 0x10;
    if (type < 0) continue;
    for (size_t slot = 0; slot < 3; ++slot) {
      if ((kSlots[static_cast<size_t>(type)] >> slot & 1) == 0) continue;
      size_t bit = slot * kSlotBits + 18;
      size_t opcode_bit = bit + 24;
      uint32_t opcode =
          Load32(data.subspan(i + opcode_bit / 8)) >> (opcode_bit % 8) & 0xF;
      if (opcode != 5) continue;
      std::span<uint8_t> field = data.subspan(i + bit / 8, 4);
      size_t shift = bit % 8;
      uint32_t all = Load32(field);
      uint32_t address = ((all >> shift) - bundle) & kFieldMask;
      Store32(field, (all & ~(kFieldMask << shift)) | address << shift);
    }
  }
}

std::vector<uint8_t> UndoRarDelta(std::span<const uint8_t> data,
                                  uint32_t channels) {
  std::vector<uint8_t> out(data.size());
  size_t from = 0;
  for (size_t channel = 0; channel < std::min<size_t>(channels, out.size());
       ++channel) {
    uint8_t value = 0;
    for (size_t i = channel; i < out.size(); i += channels) {
      value = static_cast<uint8_t>(value - data[from++]);
      out[i] = value;
    }
  }
  return out;
}

std::vector<uint8_t> UndoRarRgb(std::span<const uint8_t> data, uint32_t stride,
                                uint32_t red) {
  constexpr size_t kColours = 3;
  std::vector<uint8_t> out(data.size());
  size_t from = 0;
  // The program has the stride without the first pixel.
  size_t up = static_cast<size_t>(stride) - kColours;
  for (size_t colour = 0; colour < std::min(kColours, out.size()); ++colour) {
    int left = 0;
    for (size_t i = colour; i < out.size(); i += kColours) {
      int predicted = left;
      if (i >= up + kColours) {
        // As in PNG's Paeth filter.
        int above = out[i - up];
        int corner = out[i - up - kColours];
        int sum = left + above - corner;
        int from_left = std::abs(sum - left);
        int from_above = std::abs(sum - above);
        int from_corner = std::abs(sum - corner);
        if (from_left <= from_above && from_left <= from_corner) {
          predicted = left;
        } else if (from_above <= from_corner) {
          predicted = above;
        } else {
          predicted = corner;
        }
      }
      out[i] = static_cast<uint8_t>(predicted - data[from++]);
      left = out[i];
    }
  }
  // Red and blue were stored without green.
  for (size_t i = red; i + 2 < out.size(); i += kColours) {
    uint8_t green = out[i + 1];
    out[i] = static_cast<uint8_t>(out[i] + green);
    out[i + 2] = static_cast<uint8_t>(out[i + 2] + green);
  }
  return out;
}

std::vector<uint8_t> UndoRarAudio(std::span<const uint8_t> data,
                                  uint32_t channels) {
  constexpr int kMostWeight = 16;
  constexpr uint32_t kPeriod = 32;
  std::vector<uint8_t> out(data.size());
  size_t from = 0;
  for (size_t channel = 0; channel < std::min<size_t>(channels, out.size());
       ++channel) {
    // The last differences, what they weigh, and how far off the prediction
    // would have been with each weight one less or one more.
    std::array<int, 3> steps = {};
    std::array<int, 3> weights = {};
    std::array<uint32_t, 7> errors = {};
    int last = 0;
    int last_step = 0;
    uint32_t count = 0;
    for (size_t i = channel; i < out.size(); i += channels, ++count) {
      steps[2] = steps[1];
      steps[1] = last_step - steps[0];
      steps[0] = last_step;
      int sum = 8 * last;
      for (size_t j = 0; j < 3; ++j) sum += weights[j] * steps[j];
      int predicted = sum >> 3 & 0xFF;
      int stored = Signed(data[from++]);
      auto value = static_cast<uint8_t>(predicted - stored);
      out[i] = value;
      last_step = Signed(static_cast<uint8_t>(value - last));
      last = value;

      int error = stored * 8;
      errors[0] += static_cast<uint32_t>(std::abs(error));
      for (size_t j = 0; j < 3; ++j) {
        errors[2 * j + 1] += static_cast<uint32_t>(std::abs(error - steps[j]));
        errors[2 * j + 2] += static_cast<uint32_t>(std::abs(error + steps[j]));
      }
      if (count % kPeriod != 0) continue;
      auto best = static_cast<size_t>(
          std::distance(errors.begin(), std::ranges::min_element(errors)));
      errors = {};
      if (best == 0) continue;
      int &weight = weights[(best - 1) / 2];
      if (best % 2 == 1) {
        if (weight >= -kMostWeight) --weight;
      } else if (weight < kMostWeight) {
        ++weight;
      }
    }
  }
  return out;
}

}  // namespace refold
