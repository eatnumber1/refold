// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Chances and their logits, for the coders that mix chances (ChoiceCoder and
// MixingCoder). Stored data depends on every number in here.
//
// Chances are of 65,536. A logit is the logarithm of how much likelier a 1 is
// than a 0, times 256, and between -2048 and 2047.
#ifndef REFOLD_LOGITS_H_
#define REFOLD_LOGITS_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace refold {

inline constexpr int kLogits = 4096;

struct LogitTables {
  std::array<uint16_t, kLogits> chances = {};
  // Of the chance's highest 12 bits.
  std::array<int16_t, kLogits> logits = {};

  // Of the logit that is nearest to `logit`.
  constexpr uint16_t ChanceOf(int64_t logit) const {
    return chances[static_cast<size_t>(
        std::clamp<int64_t>(logit, -kLogits / 2, kLogits / 2 - 1) +
        kLogits / 2)];
  }
  constexpr int32_t LogitOf(uint16_t chance) const {
    return logits[chance >> 4];
  }
};

constexpr LogitTables MakeLogitTables() {
  // 65,536 / (1 + e^-x) for x from -8 to 8 in steps of a half.
  constexpr std::array<uint16_t, 33> kSigmoid = {
      22,    36,    60,    98,    162,   267,   439,   720,   1179,
      1921,  3108,  4971,  7812,  11955, 17625, 24743, 32768, 40793,
      47911, 53581, 57724, 60565, 62428, 63615, 64357, 64816, 65097,
      65269, 65374, 65438, 65476, 65500, 65514};
  LogitTables tables;
  for (size_t i = 0; i < kLogits; ++i) {
    size_t step = i >> 7;
    size_t rest = i & 127;
    tables.chances[i] = static_cast<uint16_t>(
        (kSigmoid[step] * (128 - rest) + kSigmoid[step + 1] * rest) >> 7);
  }
  // The first logit whose chance is as large.
  size_t logit = 0;
  for (size_t i = 0; i < kLogits; ++i) {
    while (logit < kLogits - 1 && tables.chances[logit] < i * 16 + 8) ++logit;
    tables.logits[i] =
        static_cast<int16_t>(static_cast<int>(logit) - kLogits / 2);
  }
  return tables;
}

inline constexpr LogitTables kLogitTables = MakeLogitTables();

}  // namespace refold

#endif  // REFOLD_LOGITS_H_
