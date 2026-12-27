// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Gives a file the inode flags that were recorded.
#ifndef REFOLD_SET_FLAGS_H_
#define REFOLD_SET_FLAGS_H_

#include <cstdint>

#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"

namespace refold {

enum class WhichFlags : uint8_t {
  // Those that a file has to get before its bytes, and a directory before its
  // entries.
  kOfNew,
  // All but those that lock the file.
  kUnlocked,
  kAll,
};

// Sets as many as the file system and our rights allow. ReadFlags says which
// ones the file then has.
void SetFlags(const bedrock::FileDescriptor &file, const Inode &inode,
              WhichFlags which);

}  // namespace refold

#endif  // REFOLD_SET_FLAGS_H_
