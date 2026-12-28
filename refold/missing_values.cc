// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/missing_values.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace refold {

double BitsOfMissingValues(std::span<const uint64_t> counts) {
  // Values this close to each other are about as likely.
  constexpr size_t kReach = 32;
  uint64_t near = 0;
  for (uint64_t count : counts.first(std::min(kReach, counts.size()))) {
    near += count;
  }
  // How much of the sound is where a value is used, and where one should be.
  double used = 0;
  double expected = 0;
  for (size_t i = 0; i < counts.size(); ++i) {
    if (i + kReach < counts.size()) near += counts[i + kReach];
    if (i > kReach) near -= counts[i - kReach - 1];
    double mean = static_cast<double>(near) / (2 * kReach + 1);
    if (counts[i] != 0) used += mean;
    expected += mean * (1 - std::exp(-mean));
  }
  // Of recordings that were not made louder it is more than 99.9%.
  if (used >= 0.97 * expected) return 0;
  double samples = 0;
  for (uint64_t count : counts) samples += static_cast<double>(count);
  return samples * std::log2(expected / used);
}

}  // namespace refold
