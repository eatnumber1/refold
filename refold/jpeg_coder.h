// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Codes the bits of refold/jpeg_model.h, each in as little as its chance
// allows. The chance is mixed from opinions of the caller and from what came
// before in the same contexts. Stored data depends on every number in here, and
// on the order in which they are added.
#ifndef REFOLD_JPEG_CODER_H_
#define REFOLD_JPEG_CODER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/bit_coder.h"
#include "refold/eight_floats.h"
#include "refold/exact_float.h"

namespace refold {

// One class writes and reads: when it reads, Bit() returns the bit that was
// written, if all else that it is given is the same. `Float` is ExactFloat, or
// SoftFloat, which makes and reads the same bytes on any machine and takes far
// longer (refold/exact_float.h). Whoever uses ExactFloat has to ask
// HasExactFloats() first, on the same thread.
template <class Float>
class JpegCoder {
 public:
  static constexpr size_t kContexts = 9;
  // How many cells a row has.
  static constexpr uint32_t kRow = 16;
  // What a bit may say, each of so many kinds of numbers.
  static constexpr uint32_t kNodes = 32;
  static constexpr uint32_t kKinds = 3;
  // How many sets of weights there are of each choice of the caller, for each
  // node.
  static constexpr uint32_t kSets = 32;
  static constexpr uint32_t kFewestTableBits = 10;
  static constexpr uint32_t kMostTableBits = 20;

  // One that writes. It has 2^table_bits rows of 64 bytes, from
  // kFewestTableBits to kMostTableBits. The reader needs the same number.
  explicit JpegCoder(uint32_t table_bits);
  // One that reads what such a one wrote. Past the end it reads zeros, so
  // anything can be read, damaged or not.
  JpegCoder(uint32_t table_bits, std::span<const uint8_t> bytes);

  bool reads() const { return coder_.reads(); }

  // Where the memory of each context is, for the nodes that share a `part`.
  using Contexts = std::array<uint32_t, kContexts>;
  struct Rows {
    std::array<uint32_t, kContexts> starts = {};
  };
  Rows RowsOf(const Contexts &contexts, uint32_t part) const;

  // What weighs the opinions of a bit, besides its node.
  struct Sets {
    // Of kKinds.
    uint32_t kind = 0;
    // Each less than kSets.
    std::array<uint32_t, 3> weights = {};
    uint32_t correction = 0;
  };
  // Each of `opinions` is the logarithm of how much likelier a 1 is than a 0.
  bool Bit(bool bit, uint32_t node, const Rows &rows,
           const EightFloats<Float> &opinions, const Sets &sets);

  // What was written, at the end.
  std::vector<uint8_t> Finish() { return coder_.Finish(); }

 private:
  // How likely a 1 is in a context: as it was all along, of 65,536, and of
  // late, of 1,024 in the highest bits, with how often it was asked in the
  // others.
  struct Cell {
    uint16_t all = 0x8000;
    uint16_t late = 0x8000;
  };
  static constexpr size_t kMixes = 5;
  static constexpr size_t kInputs = 4;
  using Inputs = std::array<EightFloats<Float>, kInputs>;
  // What the chance was where it was said to be one of these.
  static constexpr size_t kSteps = 33;
  using Correction = std::array<Float, kSteps>;

  // What is foreseen of a bit, and what it was foreseen from. None of the
  // pointers is kept beyond the bit.
  struct Guess {
    Float chance;
    std::array<Cell *, kContexts> cells;
    Inputs inputs;
    std::array<Inputs *, kMixes> weights;
    EightFloats<Float> *last_weights;
    // Of each mix, then one that never changes, and at the end the mix of all.
    EightFloats<Float> logits;
    EightFloats<Float> chances;
    // The steps of each correction that the mix is between.
    std::array<std::array<Float *, 2>, 2> around;
    Float rest;
  };

  // These two are apart so that a bit cannot be foreseen from itself, which the
  // reader could not do.
  void Foresee(uint32_t node, const Rows &rows,
               const EightFloats<Float> &opinions, const Sets &sets,
               Guess &guess);
  void Learn(Guess &guess, bool bit);

  BitCoder coder_;
  uint32_t table_bits_;
  std::vector<Cell> table_;
  // The logit of each chance of 4,096.
  std::vector<Float> logits_;
  std::array<std::vector<Inputs>, kMixes> weights_;
  std::vector<EightFloats<Float>> last_weights_;
  std::array<std::vector<Correction>, 2> corrections_;
  // How many bits were learned from, up to kMostLearned.
  int32_t learned_ = 0;
};

extern template class JpegCoder<ExactFloat>;
extern template class JpegCoder<SoftFloat>;

}  // namespace refold

#endif  // REFOLD_JPEG_CODER_H_
