// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Counts the work of a program in a counted_test (tools/counted.bzl), so that a
// test can say that something takes no more of it than it should. Unlike the
// time, it does not depend on the machine. It is the same each time, but for a
// few steps for each message where processes talk to each other: how many
// pieces a message comes in is up to the kernel.
//
// Not counted: system calls, and assembly, such as that of BLAKE3.
#ifndef REFOLD_TESTONLY_WORK_METER_H_
#define REFOLD_TESTONLY_WORK_METER_H_

#include <cstdint>

namespace refold {

struct Work {
  // How many basic blocks of the code ran. One has a fixed number of
  // instructions, so instructions grow no faster than this.
  uint64_t steps = 0;
  // The bytes that memcpy, memmove, memset, memcmp, bcmp and memchr were called
  // for, each of which is one step or none.
  uint64_t copied = 0;
  // The most memory that was allocated at one time, beyond what there was at
  // the beginning.
  uint64_t most_memory = 0;
};

// Begins to count anew. Counts what processes do that this one starts later,
// too (refold/isolated.h), as if they were one, if not two of them run at a
// time.
void StartWork();
// Since StartWork.
Work WorkSoFar();

}  // namespace refold

#endif  // REFOLD_TESTONLY_WORK_METER_H_
