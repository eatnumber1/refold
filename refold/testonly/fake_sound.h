// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes sound for tests: notes that fade, and noise.
#ifndef REFOLD_TESTONLY_FAKE_SOUND_H_
#define REFOLD_TESTONLY_FAKE_SOUND_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace refold {

struct FakeSound {
  size_t channels = 2;
  size_t frames = 0;
  // How loud the notes are, and the noise, of 32,768.
  double loudness = 8'000;
  double noise = 20;
  uint32_t seed = 1;
};
// The samples of all channels in turn.
std::vector<int16_t> MakeSound(const FakeSound &sound);
// As a file has them.
std::string SoundBytes(std::span<const int16_t> samples);

// A WAVE file of 44,100 Hz with these samples, and a chunk after them.
std::string WaveOf(size_t channels, size_t bits, std::string_view samples);

// Samples of one channel as games for the PlayStation family pack them, in
// whole frames, with a flag at the end. This stands in for a real encoder, as
// none is among refold's tools: what is packed comes back whoever made it.
std::string AdpcmOf(std::span<const int16_t> samples);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_SOUND_H_
