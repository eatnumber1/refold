// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deep_coder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/exact_float.h"

namespace refold {
namespace {

// How many sets of weights each mix has, and how many corrections there are
// that hang on the first context.
constexpr std::array<uint32_t, 6> kSetsOfMixes = {256,      256 * 16, 256 * 8,
                                                  256 * 12, 256 * 12, 256 * 12};
constexpr uint32_t kCorrectionsBits = 13;

uint32_t HashOf(uint32_t kind, uint32_t place, uint32_t context) {
  uint32_t hash =
      (context + place * 0x85EB'CA6BU) * 0x9E37'79B1U ^ kind * 0xC2B2'AE35U;
  hash ^= hash >> 15;
  hash *= 0xC2B2'AE35U;
  return hash ^ hash >> 13;
}

template <class Float>
Float LogitOf(Float chance) {
  return Logarithm(chance / (Float(1.0F) - chance));
}

template <class Float>
Float Larger(Float one, Float other) {
  return one < other ? other : one;
}

template <class Float>
Float Smaller(Float one, Float other) {
  return one < other ? one : other;
}

// Which of `parts` equal parts of 0 to 1 a chance is in.
template <class Float>
uint32_t PartOf(Float chance, uint32_t parts) {
  Float part = Clamped(chance, Float(0.0F), Float(1.0F)) *
               FromWhole<Float>(static_cast<int32_t>(parts - 1));
  return static_cast<uint32_t>(Nearest(part));
}

}  // namespace

template <class Float>
DeepCoder<Float>::DeepCoder(uint32_t table_bits)
    : table_bits_(std::clamp(table_bits, 1U, 28U)),
      table_(size_t{1} << table_bits_),
      last_weights_(kKinds) {
  static_assert(kSetsOfMixes[0] == kKinds && kSetsOfMixes[1] == kKinds * kSets);
  Inputs first;
  first.fill(Float(0.07F));
  for (size_t i = 0; i < kMixes; ++i) {
    weights_[i].assign(kSetsOfMixes[i], first);
  }
  for (LastWeights &weights : last_weights_) weights.fill(Float(1.0F / kMixes));
  Correction correction;
  for (size_t i = 0; i < kSteps; ++i) {
    correction[i] =
        Sigmoid(FromWhole<Float>(static_cast<int32_t>(i) - 16) * Float(0.5F));
  }
  corrections_[0].assign(size_t{kKinds} * kSets, correction);
  corrections_[1].assign(size_t{1} << kCorrectionsBits, correction);
}

template <class Float>
DeepCoder<Float>::DeepCoder(std::span<const uint8_t> bytes, uint32_t table_bits)
    : DeepCoder(table_bits) {
  coder_ = BitCoder(bytes);
}

// In lanes, so that a processor can add several at once, in an order that is
// always the same.
template <class Float>
Float DeepCoder<Float>::Sum(const Inputs &inputs, const Inputs &weights) {
  std::array<Float, kLanes> sums;
  for (size_t i = 0; i < kInputs; i += kLanes) {
    for (size_t lane = 0; lane < kLanes; ++lane) {
      sums[lane] = sums[lane] + inputs[i + lane] * weights[i + lane];
    }
  }
  return ((sums[0] + sums[4]) + (sums[2] + sums[6])) +
         ((sums[1] + sums[5]) + (sums[3] + sums[7]));
}

template <class Float>
typename DeepCoder<Float>::Guess DeepCoder<Float>::Foresee(
    uint32_t kind, uint32_t set, std::span<const uint32_t> contexts,
    std::span<const Float> opinions) {
  Guess guess;
  kind %= kKinds;
  guess.count = std::min(contexts.size(), kMostContexts);
  Float one(1.0F);
  Float half(0.5F);
  Float sureness;
  for (size_t i = 0; i < guess.count; ++i) {
    Memory &memory =
        table_[HashOf(kind, static_cast<uint32_t>(i), contexts[i]) >>
               (32 - table_bits_)];
    guess.memories[i] = &memory;
    Float count = FromWhole<Float>(static_cast<int32_t>(memory.count));
    // A memory is worth more once it was asked some times.
    Float sure = Smaller(one, count * Float(1.0F / 12));
    sureness = sureness + sure;
    Float all = Clamped(memory.all, Float(0.0003F), Float(0.9997F));
    Float late = Clamped(memory.late, Float(0.0005F), Float(0.9995F));
    Float latest = Clamped(memory.latest, Float(0.0005F), Float(0.9995F));
    guess.inputs[i] = LogitOf(all) * (Float(0.25F) + Float(0.75F) * sure);
    guess.inputs[kMostContexts + i] = LogitOf(late) * sure;
    guess.inputs[2 * kMostContexts + i] =
        (latest - half) * Float(4.0F) * Smaller(one, count * Float(1.0F / 120));
  }
  size_t at = 3 * kMostContexts;
  guess.inputs[at++] = Float(0.3F);
  for (Float opinion : opinions.first(std::min(opinions.size(), kMostOpinions)))
    guess.inputs[at++] = Clamped(opinion, Float(-8.0F), Float(8.0F));

  // The sets of weights: by the kind, with `set`, with how sure the memories
  // are, and with what three of them say.
  auto said = [&](size_t i) {
    return i < guess.count ? PartOf(guess.memories[i]->all, 12) : 0;
  };
  uint32_t sure = 0;
  if (guess.count > 0) {
    sure = PartOf(
        sureness / FromWhole<Float>(static_cast<int32_t>(guess.count)), 8);
  }
  std::array<uint32_t, kMixes> sets = {kind,
                                       kind * kSets + set % kSets,
                                       kind * 8 + sure,
                                       kind * 12 + said(0),
                                       kind * 12 + said(4),
                                       kind * 12 + said(guess.count / 2)};
  guess.last = &last_weights_[kind];
  Float mixed;
  for (size_t i = 0; i < kMixes; ++i) {
    guess.weights[i] = &weights_[i][sets[i]];
    guess.logits[i] = Clamped(Sum(guess.inputs, *guess.weights[i]),
                              Float(-8.0F), Float(8.0F));
    guess.chances[i] = Sigmoid(guess.logits[i]);
    mixed = mixed + guess.logits[i] * (*guess.last)[i];
  }
  guess.logits[kMixes] = Float(0.2F);
  mixed = mixed + guess.logits[kMixes] * (*guess.last)[kMixes];
  mixed = Clamped(mixed, Float(-7.9F), Float(7.9F));
  guess.mixed = Sigmoid(mixed);

  // Between 0.2 and 31.8.
  Float step = mixed * Float(2.0F) + Float(16.0F);
  int32_t below = Nearest(step - half);
  guess.rest = step - FromWhole<Float>(below);
  uint32_t first = guess.count == 0 ? 0 : contexts[0];
  std::array<Correction *, 2> corrections = {
      &corrections_[0][size_t{kind} * kSets + set % kSets],
      &corrections_[1][HashOf(kind, kMostContexts, first) >>
                       (32 - kCorrectionsBits)]};
  Float corrected;
  for (size_t i = 0; i < corrections.size(); ++i) {
    auto place = static_cast<size_t>(below);
    guess.around[i] = {&(*corrections[i])[place],
                       &(*corrections[i])[place + 1]};
    corrected = corrected + *guess.around[i][0] * (one - guess.rest) +
                *guess.around[i][1] * guess.rest;
  }
  guess.chance =
      (guess.mixed * Float(2.0F) + corrected * half) * Float(1.0F / 3);
  return guess;
}

template <class Float>
void DeepCoder<Float>::Learn(Guess &guess, bool bit) {
  Float one(1.0F);
  Float target(bit ? 1.0F : 0.0F);
  std::array<Float, 2> shares = {one - guess.rest, guess.rest};
  for (const std::array<Float *, 2> &around : guess.around) {
    for (size_t i = 0; i < shares.size(); ++i) {
      Float &step = *around[i];
      step = step + (target - step) * Float(0.01F) * shares[i];
    }
  }
  Float rate(0.002F);
  for (size_t i = 0; i < kMixes; ++i) {
    Float miss = rate * (target - guess.chances[i]);
    Inputs &weights = *guess.weights[i];
    for (size_t j = 0; j < kInputs; ++j) {
      weights[j] = weights[j] + miss * guess.inputs[j];
    }
  }
  Float miss = rate * (target - guess.mixed);
  for (size_t i = 0; i < guess.logits.size(); ++i) {
    (*guess.last)[i] = (*guess.last)[i] + miss * guess.logits[i];
  }
  for (size_t i = 0; i < guess.count; ++i) {
    Memory &memory = *guess.memories[i];
    memory.count = std::min(memory.count + 1, 1000U);
    Float count = FromWhole<Float>(static_cast<int32_t>(memory.count));
    memory.all = memory.all + (target - memory.all) / (count + Float(0.6F));
    memory.late = memory.late + (target - memory.late) *
                                    Larger(Float(0.05F), one / (count + one));
    memory.latest =
        memory.latest + (target - memory.latest) *
                            Larger(Float(0.012F), one / (count + Float(1.5F)));
  }
}

template <class Float>
bool DeepCoder<Float>::Bit(bool bit, uint32_t kind, uint32_t set,
                           std::span<const uint32_t> contexts,
                           std::span<const Float> opinions) {
  Guess guess = Foresee(kind, set, contexts, opinions);
  Float chance = Clamped(guess.chance, Float(0.0002F), Float(0.9998F));
  // From here on `bit` is what the reader has too.
  bit = coder_.Code(bit,
                    static_cast<uint16_t>(Nearest(chance * Float(65'536.0F))));
  Learn(guess, bit);
  return bit;
}

template class DeepCoder<ExactFloat>;
template class DeepCoder<SoftFloat>;

}  // namespace refold
