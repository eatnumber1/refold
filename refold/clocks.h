// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a piece of work took.
#ifndef REFOLD_CLOCKS_H_
#define REFOLD_CLOCKS_H_

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace refold {

// Of this thread's processor time, and of a wall clock.
struct Clocks {
  absl::Duration cpu = absl::ZeroDuration();
  absl::Duration wall = absl::ZeroDuration();

  Clocks &operator+=(const Clocks &other) {
    cpu += other.cpu;
    wall += other.wall;
    return *this;
  }
  Clocks operator-(const Clocks &other) const {
    return {.cpu = cpu - other.cpu, .wall = wall - other.wall};
  }
};

absl::StatusOr<Clocks> ReadClocks();

}  // namespace refold

#endif  // REFOLD_CLOCKS_H_
