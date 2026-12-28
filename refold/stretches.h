// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Stretches of a file that follow one another, as a record that may be damaged
// says them. That those which are taken do not overlap is proven
// (refold/core/proof/stretches_proof.cc).
#ifndef REFOLD_STRETCHES_H_
#define REFOLD_STRETCHES_H_

#include <cstdint>

namespace refold {

// Only stretches with a byte from `begin` to before `end` are taken. The first
// may begin before that, and the last may end behind it.
class Stretches {
 public:
  Stretches(uint64_t begin, uint64_t end) : begin_(begin), end_(end) {}

  // Where the last one ends, or `begin` if there is none.
  uint64_t place() const { return place_; }

  // The next stretch, of `size` bytes. False, and nothing is taken, for one
  // that begins before place() and is not the first, that is empty, or that is
  // elsewhere.
  bool Add(uint64_t begin, uint64_t size);

 private:
  const uint64_t begin_;
  const uint64_t end_;
  uint64_t place_ = begin_;
  bool has_one_ = false;
};

}  // namespace refold

#endif  // REFOLD_STRETCHES_H_
