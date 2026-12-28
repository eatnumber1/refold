// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_matches.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/sound_model.h"

namespace refold {
namespace {

using Wave = std::complex<float>;

// The product without the standard's care for infinities, which is slow.
Wave Times(Wave one, Wave other) {
  return {one.real() * other.real() - one.imag() * other.imag(),
          one.real() * other.imag() + one.imag() * other.real()};
}

// Fourier transforms of kSize numbers.
class Transform {
 public:
  static constexpr size_t kSize = 32'768;

  Transform() : turns_(kSize / 2), places_(kSize) {
    for (size_t i = 0; i < turns_.size(); ++i) {
      double angle = 2 * std::numbers::pi * static_cast<double>(i) / kSize;
      turns_[i] = {static_cast<float>(std::cos(angle)),
                   static_cast<float>(-std::sin(angle))};
    }
    for (size_t i = 1; i < kSize; ++i) {
      places_[i] = places_[i / 2] / 2 + (i % 2 == 0 ? 0 : kSize / 2);
    }
  }

  void Run(std::span<Wave> values) const {
    for (size_t i = 0; i < kSize; ++i) {
      if (i < places_[i]) std::swap(values[i], values[places_[i]]);
    }
    for (size_t half = 1; half < kSize; half *= 2) {
      for (size_t start = 0; start < kSize; start += 2 * half) {
        std::span<Wave> first = values.subspan(start, half);
        std::span<Wave> second = values.subspan(start + half, half);
        for (size_t i = 0; i < half; ++i) {
          Wave turned = Times(second[i], turns_[i * (kSize / 2 / half)]);
          second[i] = first[i] - turned;
          first[i] = first[i] + turned;
        }
      }
    }
  }

 private:
  std::vector<Wave> turns_;
  std::vector<size_t> places_;
};

struct Candidate {
  // How much of the block it explains.
  double score = 0;
  size_t back = 0;
};

// The matches of each block of one channel, whose errors without any are
// `errors`: where they were alike, so are the samples, as far as they could not
// be foreseen.
std::vector<SoundMatches> MatchesOf(const Transform &transform,
                                    std::span<const float> errors) {
  constexpr size_t kSize = Transform::kSize;
  // Of each half of a transform, places are looked at in the first.
  constexpr size_t kPart = kSize / 2;
  std::vector<std::vector<Wave>> parts;
  for (size_t start = 0; start < errors.size(); start += kPart) {
    std::span<const float> part =
        errors.subspan(start, std::min(kSize, errors.size() - start));
    std::vector<Wave> &waves = parts.emplace_back(kSize);
    std::ranges::copy(part, waves.begin());
    transform.Run(waves);
  }
  std::vector<double> powers = {0};
  for (float error : errors) {
    powers.push_back(powers.back() + double{error} * double{error});
  }

  std::vector<SoundMatches> matches;
  std::vector<Wave> of_block(kSize);
  std::vector<Wave> product(kSize);
  std::vector<float> left;
  for (size_t at = 0; at < errors.size(); at += kSoundBlock) {
    SoundMatches &found = matches.emplace_back();
    size_t size = std::min(kSoundBlock, errors.size() - at);
    double power = powers[at + size] - powers[at];
    if (power <= 0) continue;
    std::ranges::fill(of_block, Wave());
    std::ranges::copy(errors.subspan(at, size), of_block.begin());
    transform.Run(of_block);

    // The best of each stretch of so many places.
    constexpr size_t kStretch = 512;
    std::vector<Candidate> candidates;
    for (size_t start = 0; start < at; start += kPart) {
      const std::vector<Wave> &part = parts[start / kPart];
      for (size_t i = 0; i < kSize; ++i) {
        // Its mirror image, so that the same transform goes back.
        product[i] = Times(std::conj(part[i]), of_block[i]);
      }
      transform.Run(product);
      Candidate best;
      for (size_t i = 0; i < kPart; ++i) {
        size_t place = start + i;
        // All of it, and what is looked at around it, lies before the block.
        if (place + size + kSoundMatchReach > at) break;
        if (i % kStretch == 0) {
          candidates.push_back(std::exchange(best, {}));
        }
        double alike = double{product[i].real()} / kSize;
        double score = alike * alike /
                       (powers[place + size] - powers[place] + 1e-3 * power);
        if (score > best.score) best = {.score = score, .back = at - place};
      }
      candidates.push_back(best);
    }
    constexpr size_t kLookedAt = 24;
    size_t count = std::min(kLookedAt, candidates.size());
    std::ranges::partial_sort(
        candidates, candidates.begin() + static_cast<ptrdiff_t>(count),
        std::ranges::greater(), &Candidate::score);

    // One after the other, each by what those before it leave.
    std::span<const float> block = errors.subspan(at, size);
    left.assign(block.begin(), block.end());
    for (uint32_t &match : found) {
      Candidate best;
      double best_part = 0;
      double left_power = 0;
      for (float value : left) left_power += double{value} * double{value};
      for (const Candidate &candidate : std::span(candidates).first(count)) {
        if (candidate.back == 0) continue;
        std::span<const float> like = errors.subspan(at - candidate.back, size);
        float alike = 0;
        for (size_t i = 0; i < size; ++i) alike += left[i] * like[i];
        double like_power = powers[at - candidate.back + size] -
                            powers[at - candidate.back] + 1e-3 * power;
        double score = double{alike} * double{alike} / like_power;
        if (score > best.score) {
          best = {.score = score, .back = candidate.back};
          best_part = double{alike} / like_power;
        }
      }
      // Less is as likely chance.
      if (best.score < 0.02 * left_power) break;
      match = static_cast<uint32_t>(best.back);
      std::span<const float> like = errors.subspan(at - best.back, size);
      for (size_t i = 0; i < size; ++i) {
        left[i] -= static_cast<float>(best_part) * like[i];
      }
    }
  }
  return matches;
}

// About how much it takes to write the errors.
double BitsOf(std::span<const float> errors) {
  double bits = 0;
  double late = 1;
  for (float error : errors) {
    double size = std::abs(double{error}) + 0.3;
    bits += std::log2(late) + size / late;
    late += (size - late) * 0.03;
  }
  return bits;
}

}  // namespace

absl::StatusOr<SoundSettings> FitSound(size_t channels,
                                       std::span<const int16_t> samples) {
  static const Transform *transform = new Transform();
  SoundSettings settings;
  ASSIGN_OR_RETURN(auto errors, SoundErrors(settings, channels, samples));
  for (size_t i = 0; i < channels; ++i) {
    settings.matches[i] = MatchesOf(*transform, errors[i]);
  }
  // Each try takes as long as to write what is tried, and the start of the
  // sound chooses nearly as well as all of it. The start goes on until it has a
  // quarter of all the loudness, as silence chooses nothing.
  constexpr size_t kLeastTried = size_t{1} << 16;
  double loudness = 0;
  for (int16_t sample : samples)
    loudness += std::abs(static_cast<double>(sample));
  size_t tried = std::min(channels * kLeastTried, samples.size());
  double heard = 0;
  for (size_t i = 0; i < samples.size() && heard < loudness / 4; ++i) {
    heard += std::abs(static_cast<double>(samples[i]));
    tried = std::max(tried, i / channels * channels + channels);
  }
  uint32_t best = 0;
  double least = std::numeric_limits<double>::infinity();
  for (; settings.keep < kSoundKeeps; ++settings.keep) {
    ASSIGN_OR_RETURN(errors,
                     SoundErrors(settings, channels, samples.first(tried)));
    double bits = 0;
    for (const std::vector<float> &channel : errors) bits += BitsOf(channel);
    // It is worse than the one before, so the next will be too.
    if (bits >= least) break;
    least = bits;
    best = settings.keep;
  }
  settings.keep = best;
  return settings;
}

}  // namespace refold
