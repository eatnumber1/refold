// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_MEMORY_LIMIT_H_
#define REFOLD_MEMORY_LIMIT_H_

#include <cstdint>
#include <string_view>

namespace refold {

// How much memory this process may take: what the machine has, or less where a
// control group of cgroups(7), version 2, is allowed less, as in a container.
// The files of /proc and /sys are looked for under `root`.
uint64_t MemoryLimit(std::string_view root = "");

}  // namespace refold

#endif  // REFOLD_MEMORY_LIMIT_H_
