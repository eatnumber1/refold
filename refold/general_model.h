// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Foresees the bits of data of any kind, for the deep archive, where time does
// not count. Each of up to 128 contexts (refold/general_history.h) remembers
// what it was followed by, and says how likely a 1 is. Several sets of weights
// mix what they say, and a second layer mixes the results. All of it is learned
// from the bits as they come, the same by who writes and who reads.
//
// It computes with integers alone (refold/general_step.h), so it is the same on
// every machine. Stored data depends on all of this.
#ifndef REFOLD_GENERAL_MODEL_H_
#define REFOLD_GENERAL_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "refold/general_history.h"
#include "refold/general_step.h"

namespace refold {

class GeneralModel {
 public:
  static constexpr size_t kMostContexts = 128;
  static constexpr uint32_t kFewestTableBits = 10;
  static constexpr uint32_t kMostTableBits = 26;

  struct Options {
    // At least one. Those beyond kMostContexts are left out.
    std::vector<GeneralContext> contexts;
    // It remembers 2^table_bits half bytes of all contexts, in 64 bytes each.
    uint32_t table_bits = 22;
    // How many bytes will come at most.
    size_t size = 0;
  };

  explicit GeneralModel(const Options &options);

  // How likely the next bit is a 1, of 65,536 and never 0. Bytes begin with
  // their highest bit.
  uint16_t Foresee();
  // What it was. There has to be one Foresee() before each.
  void Learn(bool bit);

  // The whole bytes so far.
  std::span<const uint8_t> bytes() const { return history_.bytes(); }
  // Only at the end.
  std::vector<uint8_t> Take() { return history_.Take(); }

 private:
  // The bits of half a byte in one context, by those before them in it: 1 for
  // the first, 2 and 3 for the second and so on. The place of 0 has what the
  // context is.
  struct alignas(64) Line {
    // So that another context is seen for one, which 0 is not.
    uint16_t check = 0;
    // For the first half of a byte: the byte that came the last time, and how
    // often it came one after the other.
    uint8_t run = 0;
    uint8_t byte = 0;
    std::array<SeenBits, 15> bits;
  };
  static_assert(sizeof(Line) == 64);

  static constexpr size_t kRunKinds = size_t{16} * 8 * 2;
  // What is known of one context, for the byte and the bit that come next.
  struct Memory {
    GeneralContext context;
    uint32_t hash = 0;
    Line *first = nullptr;
    Line *line = nullptr;
    // What was foreseen from, for Learn. nullptr if there was nothing.
    LearnedChance *run = nullptr;
    LearnedChance *kind = nullptr;
    std::array<LearnedChance, kRunKinds> runs;
    std::array<LearnedChance, kSeenKinds> kinds;
  };

  // Where bytes like the last ones came before: the longest of those that are
  // looked for by a number of bytes.
  struct Match {
    size_t least = 0;
    std::vector<uint32_t> places;
    // Behind those bytes, and how many they are. There is none without a
    // length.
    size_t at = 0;
    uint32_t length = 0;
    LearnedChance *chance = nullptr;
    bool bit = false;
    std::array<LearnedChance, 128> chances;
  };

  // Weights for a number of opinions, of which each bit takes one row.
  class Mixer {
   public:
    Mixer(size_t rows, size_t opinions, int32_t first);
    int32_t Mix(size_t row, std::span<const int32_t> opinions);
    void Learn(bool bit, std::span<const int32_t> opinions, bool faster_first);

   private:
    size_t opinions_;
    std::vector<int32_t> weights_;
    std::vector<uint32_t> used_;
    size_t row_ = 0;
    uint16_t chance_ = 0;
  };

  // What the chance was where it was said to be one of 33, in one context.
  class Correction {
   public:
    explicit Correction(size_t contexts);
    uint16_t Correct(size_t context, int32_t logit);
    void Learn(bool bit);

   private:
    static constexpr size_t kSteps = 33;
    std::vector<LearnedChance> steps_;
    size_t nearest_ = 0;
  };

  void BeginByte();
  // Finds the lines of the half byte that begins.
  void BeginHalf();
  Line &FindLine(uint32_t hash);
  void FindMatches();
  void ForeseeFromContexts();
  void ForeseeFromMatches();
  uint16_t Mix();
  void EndByte();

  GeneralHistory history_;
  std::vector<Memory> memories_;
  std::vector<Line> lines_;
  uint32_t table_bits_;
  std::array<Match, 3> matches_;

  // The bits of this byte so far, behind a 1, and how many are left with the
  // next.
  uint32_t begun_ = 1;
  uint32_t left_ = 8;

  std::vector<int32_t> opinions_;
  // How many contexts were seen before, and what the longest match says: 0 for
  // nothing, or 1 more than the bit; and how long it is, in 8 steps.
  uint32_t sure_ = 0;
  uint32_t matched_ = 0;
  uint32_t match_step_ = 0;

  std::vector<Mixer> mixers_;
  std::vector<int32_t> mixed_;
  std::vector<Mixer> last_mixers_;
  std::vector<Correction> corrections_;
};

}  // namespace refold

#endif  // REFOLD_GENERAL_MODEL_H_
