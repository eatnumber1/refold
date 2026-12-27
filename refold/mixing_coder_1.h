// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The coder of h264-pack 1, as it was. Nothing new is written with it, and
// nothing in here may change, for it reads what is stored. MixingCoder
// (refold/mixing_coder.h) took its place.
//
// Codes choices like ChoiceCoder, with more effort for each bit: more contexts,
// two memories of each, three sets of weights, and a last correction. It is for
// data of which little can be foreseen, such as the elements of a video that is
// already compressed.
//
// One class writes and reads, as in ChoiceCoder: each method takes the value
// and returns it when it writes, and returns the one that was written when it
// reads. What is learned from a bit is only what the reader knows too.
//
// Stored data depends on every number in here: a change makes another version
// of each format that uses it. Everything is done in integers, so that it is
// the same on every machine.
#ifndef REFOLD_MIXING_CODER_1_H_
#define REFOLD_MIXING_CODER_1_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"

namespace refold::version_1 {

class MixingCoder {
 public:
  // How many contexts a bit may have, how many kinds of bits there are, and how
  // many sets of weights each kind has.
  static constexpr size_t kMostContexts = 12;
  static constexpr uint32_t kKinds = 128;
  static constexpr uint32_t kSets = 16;

  // One that writes.
  MixingCoder();
  // One that reads what such a one wrote. Past the end it reads zeros, so
  // anything can be read, damaged or not.
  explicit MixingCoder(std::span<const uint8_t> bytes);

  bool reads() const { return coder_.reads(); }

  // `kind` says what is chosen, `set` which weights it has beside those of its
  // kind, and each of `contexts` something that the choice may hang on. The
  // first of them has weights of its own too.
  bool Bit(bool bit, uint32_t kind, uint32_t set,
           std::span<const uint32_t> contexts);
  // One of which nothing is foreseen.
  bool PlainBit(bool bit) { return coder_.Code(bit, 1U << 15); }
  // The lowest `count` such bits, of at most 32.
  uint32_t Bits(uint32_t value, uint32_t count);

  // What was written, at the end.
  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  // How often a bit was 1: over all the time, and lately.
  struct Counter {
    uint16_t slow = 1U << 15;
    uint16_t fast = 1U << 15;
    uint16_t count = 0;
  };
  // Each context gives two opinions, and there is one that never changes.
  static constexpr size_t kOpinions = 2 * kMostContexts + 1;
  using Weights = std::array<int32_t, kOpinions>;
  // What the chance was where it was said to be one of these.
  static constexpr size_t kSteps = 33;
  using Correction = std::array<uint16_t, kSteps>;

  // What is foreseen of a bit, and what it was foreseen from. None of the
  // pointers is kept beyond the bit.
  struct Guess {
    // That it is 1, of 65,536; and what each of the weights says of that.
    uint16_t chance = 0;
    std::array<int32_t, 3> chances;
    size_t contexts = 0;
    std::array<Counter *, kMostContexts> counters;
    // Two of each context, and the one that never changes.
    std::array<int32_t, kOpinions> opinions;
    std::array<Weights *, 3> weights;
    // The two steps of the correction that the chance is between, and how far
    // it is from the first, of 128.
    std::array<uint16_t *, 2> around;
    int32_t rest = 0;
  };

  // These two are apart so that a bit cannot be foreseen from itself, which
  // the reader could not do.
  Guess Foresee(uint32_t kind, uint32_t set,
                std::span<const uint32_t> contexts);
  void Learn(const Guess &guess, bool bit);

  BitCoder coder_;
  std::vector<Counter> table_;
  std::vector<Weights> weights_of_kinds_;
  std::vector<Weights> weights_of_sets_;
  std::vector<Weights> weights_of_contexts_;
  std::vector<Correction> corrections_;
};

}  // namespace refold::version_1

#endif  // REFOLD_MIXING_CODER_1_H_
