// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/stretches.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "refold/core/join.h"

namespace refold {

bool Stretches::Add(uint64_t begin, uint64_t size) {
  std::optional<uint64_t> end = EndOfPart(begin, size);
  if (!end.has_value() || size == 0 || std::max(begin, begin_) >= end_ ||
      *end <= begin_ || (has_one_ && begin < place_)) {
    return false;
  }
  place_ = *end;
  has_one_ = true;
  return true;
}

}  // namespace refold
