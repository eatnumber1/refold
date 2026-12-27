// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Random files as RAR 3 and 4 pack them, the same for a seed.
#ifndef REFOLD_TESTONLY_RAR3_FILES_H_
#define REFOLD_TESTONLY_RAR3_FILES_H_

#include <cstdint>
#include <string>
#include <vector>

namespace refold {

struct Rar3File {
  std::string contents;
  std::string packed;
  // Whether it needs those before it.
  bool solid = false;
};

// Each has several blocks, of both methods, with filters over some, and some
// files are longer than the 4 MiB that a distance reaches.
std::vector<Rar3File> RandomRar3Files(uint32_t seed);

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR3_FILES_H_
