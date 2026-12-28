// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes bits like MixingCoder, for the deep archive, where time does not count:
// three memories of each context, six sets of weights whose results are mixed
// again, and opinions of the caller's own, such as those of a SmallNetwork.
//
// One class writes and reads. When it writes, Bit() takes the bit; when it
// reads, it returns the one that was written, if the contexts and the opinions
// are the same. What is learned from a bit is only what the reader knows too.
//
// `Float` is ExactFloat, or SoftFloat, which makes and reads the same bytes on
// any machine and takes far longer (refold/exact_float.h). Whoever uses
// ExactFloat has to ask HasExactFloats() first, on the same thread.
//
// Stored data depends on every number in here, and on the order in which they
// are added.
#ifndef REFOLD_DEEP_CODER_H_
#define REFOLD_DEEP_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/exact_float.h"

namespace refold {

template <class Float>
class DeepCoder {
 public:
  static constexpr size_t kMostContexts = 28;
  static constexpr size_t kMostOpinions = 11;
  static constexpr uint32_t kKinds = 256;
  static constexpr uint32_t kSets = 16;

  // One that writes. It has 2^table_bits memories of 16 bytes, for at most 28
  // bits. The reader needs the same number.
  explicit DeepCoder(uint32_t table_bits);
  // One that reads what such a one wrote. Past the end it reads zeros, so
  // anything can be read, damaged or not.
  DeepCoder(std::span<const uint8_t> bytes, uint32_t table_bits);

  bool reads() const { return coder_.reads(); }

  // `kind` says what is chosen, `set` which weights it has beside those of its
  // kind, and each of `contexts` something that the choice may hang on. The
  // first of them has a correction of its own. Each of `opinions` is a logit.
  // More than the most of either are left out.
  bool Bit(bool bit, uint32_t kind, uint32_t set,
           std::span<const uint32_t> contexts,
           std::span<const Float> opinions = {});

  // What was written, at the end.
  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  // What is known of a context: how likely a 1 is, as it was all along and of
  // late, and how often it was asked.
  struct Memory {
    Float all = Float(0.5F);
    Float late = Float(0.5F);
    Float latest = Float(0.5F);
    uint32_t count = 0;
  };
  static constexpr size_t kLanes = 8;
  // Three of each context, one that never changes, and the caller's. A multiple
  // of kLanes, so some are always 0.
  static constexpr size_t kInputs = 96;
  static_assert(kInputs >= 3 * kMostContexts + 1 + kMostOpinions);
  static_assert(kInputs % kLanes == 0);
  using Inputs = std::array<Float, kInputs>;
  static constexpr size_t kMixes = 6;
  // One for each mix, and one that never changes.
  using LastWeights = std::array<Float, kMixes + 1>;
  // What the chance was where it was said to be one of these.
  static constexpr size_t kSteps = 33;
  using Correction = std::array<Float, kSteps>;

  // What is foreseen of a bit, and what it was foreseen from. None of the
  // pointers is kept beyond the bit.
  struct Guess {
    Float chance;
    size_t count = 0;
    std::array<Memory *, kMostContexts> memories;
    Inputs inputs;
    std::array<Inputs *, kMixes> weights;
    // Of each mix, its logit and the chance. The last logit never changes.
    std::array<Float, kMixes + 1> logits;
    std::array<Float, kMixes> chances;
    LastWeights *last = nullptr;
    // Before the corrections, and the steps of each that it is between.
    Float mixed;
    std::array<std::array<Float *, 2>, 2> around;
    Float rest;
  };

  // These two are apart so that a bit cannot be foreseen from itself, which
  // the reader could not do.
  Guess Foresee(uint32_t kind, uint32_t set, std::span<const uint32_t> contexts,
                std::span<const Float> opinions);
  void Learn(Guess &guess, bool bit);

  static Float Sum(const Inputs &inputs, const Inputs &weights);

  BitCoder coder_;
  uint32_t table_bits_ = 0;
  std::vector<Memory> table_;
  std::array<std::vector<Inputs>, kMixes> weights_;
  std::vector<LastWeights> last_weights_;
  std::array<std::vector<Correction>, 2> corrections_;
};

extern template class DeepCoder<ExactFloat>;
extern template class DeepCoder<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_DEEP_CODER_H_
