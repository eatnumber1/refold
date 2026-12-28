// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Functions that run in a process of their own, so that a fault in a borrowed
// library cannot reach the memory that decides what is kept and what may go
// (DESIGN.md, "What is proven").
#ifndef REFOLD_ISOLATED_H_
#define REFOLD_ISOLATED_H_

#include <cstddef>
#include <memory>
#include <vector>

#include "refold/core/pieces.h"

namespace refold {

// `functions`, but each Open runs in a new process. It has none of this
// process's files and may open none but such as have no name (O_TMPFILE); it
// reads its inputs by asking this process for them. It may start no process or
// thread. So whatever a function does, all it can do here is to give wrong
// bytes or an error, or never to end. A crash is kInternal.
//
// Of the processes that wait for the next read at most `most_waiting` stay. The
// one that was used least lately ends, and a later read starts another, which
// opens the same again.
//
// What comes in parts (Bytes::PartsFrom) is made in up to `threads` more
// processes at once: all the parts that one read needs, and the next ones where
// somebody reads on and on (refold/read_ahead.h). With 0 there is one process
// for each thread that reads.
//
// Each new process starts as a copy of this one as it is during this call, not
// later (refold/starter.h). So this is called before there is another thread.
// Afterwards any thread may open and read.
std::vector<std::shared_ptr<const Function>> Isolated(
    std::vector<std::shared_ptr<const Function>> functions, size_t most_waiting,
    size_t threads);

}  // namespace refold

#endif  // REFOLD_ISOLATED_H_
