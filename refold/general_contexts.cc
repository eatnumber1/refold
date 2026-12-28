// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/general_history.h"
#include "refold/general_model.h"
#include "refold/general_pack.h"

namespace refold {
namespace {

using Guess = GeneralContext::Guess;
using After = GeneralContext::After;
using Text = GeneralContext::Text;

// GeneralModel looks at how many of the first 11 are known, so those are of
// more and more bytes. The very first is always the same.
//
// Each of these made some public file smaller, and leaving any out makes most
// files of 256 KiB and more a little larger.
constexpr auto kContexts = std::to_array<GeneralContext>({
    {.modulo = 1},
    {.last = 1},
    {.last = 2},
    {.last = 3},
    {.last = 4},
    {.last = 5},
    {.last = 6},
    {.last = 8},
    {.last = 12},
    {.words = 0b1},
    {.words = 0b11},
    {.before = 0xFF00},
    {.before = 0xFF'FF00},
    {.before = 0xFF'00FF},
    {.above = 0xFF'0000'0000, .column = true},
    {.before = 0xFF, .above = 0xFF'0000'0000},
    {.before = 0xFF, .above = 0xFF'FF00'0000'0000},
    {.before = 0xFF, .column = true},
    {.before = 0xFF00, .modulo = 4},
    {.after = After::kTwoTwo},
    {.after = After::kThreeOne},
    {.before = 0xFF, .above = 0xFF'0000'0000, .is_long = true},
    {.before = 0xFF'FF00'0000},
    {.before = 0xFFFF'FF00'0000},
    {.x86 = 2},
    {.x86 = 3},
    {.before = 0xFFFF'0000'0000'0000},
    {.fours = true},
    {.text = Text::kShapeOfTwo},
    {.text = Text::kShapeOfFour},
    {.x86 = 5},
    {.x86 = 6},
    {.fours = true, .fours_before = 0xFFE0'0000'FFE0'0000},
    {.fours = true, .fours_before = 0xFFFF'0000'FFFF'0000},
    {.after = After::kZeroAndBefore},
    {.before = 0xFF'0000'00FF},
    {.before = 0xFFFF'0000},
    {.before = 0xFF'0000},
    {.last = 7},
    {.last = 10},
    {.last = 16},
    {.last = 24},
    {.last = 1, .words = 0b1},
    {.words = 0b111},
    {.before = 0xF0F0'F0FF},
    {.before = 0xF8'F8F8},
    {.column = true},
    {.above = 0xFF'0000'0000, .modulo = 4},
    {.above = 0xFF'0000'0000, .is_long = true, .column = true},
    {.before = 0xFF, .above = 0xFF'FF00'0000'0000, .is_long = true},
    {.before = 0xFF, .is_long = true, .column = true},
    {.is_long = true, .guess = Guess::kLeftAndAbove},
    {.is_long = true, .guess = Guess::kAboveAndItsAbove},
    {.guess = Guess::kLeftAndAbove},
    {.guess = Guess::kAboveAndItsAbove},
    {.before = 0xFF00'0000},
    {.before = 0xFFFF, .above = 0xFF'0000'0000},
    {.after = After::kOneTwo},
    {.after = After::kOneThree},
    {.after = After::kTwoThree},
    {.after = After::kTwoOne},
    {.after = After::kThreeTwo},
    {.after = After::kEach},
    {.text = Text::kColumnAndAbove},
    {.text = Text::kAboveAndLast},
    {.text = Text::kThreeAboveAndLast},
    {.text = Text::kTwoAboveAndTwoLast},
    {.text = Text::kLineBeginningAndColumn},
    {.text = Text::kShapeOfEight},
    {.text = Text::kShapeOfTwelve},
    {.text = Text::kShapeOfFiveAndLast},
    {.text = Text::kShapeOfThreeAndAbove},
    {.text = Text::kLineBeginningAndWord},
    {.text = Text::kFieldAndWord},
    {.text = Text::kNumberAndWords},
    {.text = Text::kLastAndWordBefore},
    {.text = Text::kShortShapeAndLast},
    {.text = Text::kShortShapeAndWord},
    {.x86 = 4},
    {.before = 0xFF, .x86 = 4},
    {.x86 = 7},
    {.x86 = 8},
    {.before = 0xFFFF, .x86 = 3},
    {.fours = true, .fours_before = 0xFC00'0000},
    {.fours = true, .fours_before = 0xFC00'0000'FC00'0000},
    {.fours = true, .fours_before = 0xFFFF'0000},
    {.fours = true, .fours_before = 0xFFFF'FFFF},
    {.fours = true, .fours_before = 0xFC1F'0000},
});
static_assert(kContexts.size() <= GeneralModel::kMostContexts);

}  // namespace

std::span<const GeneralContext> GeneralContexts() { return kContexts; }

GeneralSettings UsualGeneralSettings(BranchCode code, size_t size,
                                     uint32_t most_table_bits) {
  GeneralSettings settings;
  settings.code = code;
  for (size_t i = 0; i < kContexts.size(); ++i) settings.contexts[i] = true;
  // Two lines for each byte in each context, though many are the same.
  settings.table_bits = std::clamp(
      static_cast<uint32_t>(std::bit_width(2 * size * kContexts.size())),
      GeneralModel::kFewestTableBits,
      std::clamp(most_table_bits, GeneralModel::kFewestTableBits,
                 GeneralModel::kMostTableBits));
  return settings;
}

}  // namespace refold
