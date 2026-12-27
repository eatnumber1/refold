// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/clocks.h"

#include <time.h>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

absl::StatusOr<Clocks> ReadClocks() {
  ASSIGN_OR_RETURN(struct timespec cpu,
                   bedrock::syscalls::clock_gettime(CLOCK_THREAD_CPUTIME_ID));
  ASSIGN_OR_RETURN(struct timespec wall,
                   bedrock::syscalls::clock_gettime(CLOCK_MONOTONIC));
  return Clocks{.cpu = absl::DurationFromTimespec(cpu),
                .wall = absl::DurationFromTimespec(wall)};
}

}  // namespace refold
