// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Functions that run in a process of their own, so that a fault in a borrowed
// library cannot reach the memory that decides what is kept and what may go
// (DESIGN.md, "What is proven").
#ifndef REFOLD_ISOLATED_H_
#define REFOLD_ISOLATED_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "refold/core/pieces.h"

namespace refold {

// How many processes may wait for a read, and how much memory they may have.
struct WaitingLimits {
  size_t processes = 0;
  // Of all together. The one that was used last may have more.
  uint64_t bytes = std::numeric_limits<uint64_t>::max();
  // One is taken to have as many bytes as the object that it opened, and no
  // more than this.
  uint64_t bytes_of_each = std::numeric_limits<uint64_t>::max();
};

// `functions`, but each Open runs in a new process. It has none of this
// process's files and may open none but such as have no name (O_TMPFILE); it
// reads its inputs by asking this process for them. It may start no process or
// thread. So whatever a function does, all it can do here is to give wrong
// bytes or an error, or never to end. A crash is kInternal.
//
// Of the processes that wait for the next read only those within `limits` stay.
// The one that was used least lately ends, and a later read starts another,
// which opens the same again.
//
// A new process starts as a copy of this one, so it is as sound as this one was
// then, and has any lock that another thread held then, for good. So nothing
// may open or read such an object while another thread runs that takes locks
// which a function needs too. It ends with the thread that started it.
//
// If the signal for a child's end (SIGCHLD) is ignored, it no longer is.
std::vector<std::shared_ptr<const Function>> Isolated(
    std::vector<std::shared_ptr<const Function>> functions,
    const WaitingLimits &limits);

}  // namespace refold

#endif  // REFOLD_ISOLATED_H_
