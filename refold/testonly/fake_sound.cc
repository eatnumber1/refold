// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/fake_sound.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "refold/testonly/fake_zip.h"

namespace refold {

std::vector<int16_t> MakeSound(const FakeSound &sound) {
  constexpr size_t kNoteFrames = 5'000;
  std::mt19937 random(sound.seed);
  std::vector<int16_t> samples;
  double pitch = 0;
  for (size_t i = 0; i < sound.frames; ++i) {
    if (i % kNoteFrames == 0) pitch = 0.02 + random() % 100 * 0.002;
    auto at = static_cast<double>(i % kNoteFrames);
    double note = std::exp(at * -0.0005) *
                  (std::sin(at * pitch) + 0.4 * std::sin(at * pitch * 2.01));
    for (size_t channel = 0; channel < sound.channels; ++channel) {
      double noise = random() % 2'001 / 1'000.0 - 1;
      double value = note * sound.loudness * (channel == 0 ? 0.6 : 0.4) +
                     noise * sound.noise;
      samples.push_back(static_cast<int16_t>(
          std::lround(std::clamp(value, -32'768.0, 32'767.0))));
    }
  }
  return samples;
}

std::string SoundBytes(std::span<const int16_t> samples) {
  std::string bytes;
  for (int16_t sample : samples) {
    bytes += LittleEndian(static_cast<uint16_t>(sample), 2);
  }
  return bytes;
}

std::string WaveOf(size_t channels, size_t bits, std::string_view samples) {
  size_t frame_bytes = channels * bits / 8;
  std::string file = absl::StrCat(
      "WAVEfmt ", LittleEndian(16, 4), LittleEndian(1, 2),
      LittleEndian(channels, 2), LittleEndian(44'100, 4),
      LittleEndian(44'100 * frame_bytes, 4), LittleEndian(frame_bytes, 2),
      LittleEndian(bits, 2), "data", LittleEndian(samples.size(), 4), samples,
      "LIST", LittleEndian(4, 4), "INFO");
  return absl::StrCat("RIFF", LittleEndian(file.size(), 4), file);
}

}  // namespace refold
