// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Random files as RAR 5 packs them, the same for a seed.
#ifndef REFOLD_TESTONLY_RAR5_FILES_H_
#define REFOLD_TESTONLY_RAR5_FILES_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace refold {

struct Rar5File {
  std::string contents;
  std::string packed;
  // Whether it needs those before it.
  bool solid = false;
};

// That of the files: the smallest that RAR 5 has times 2^3.
inline constexpr int kRar5FilesDictionaryBits = 3;
inline constexpr size_t kRar5FilesDictionary = size_t{1} << 20;

// Each has several blocks, with filters over some, and some files are longer
// than the dictionary.
std::vector<Rar5File> RandomRar5Files(uint32_t seed);

}  // namespace refold

#endif  // REFOLD_TESTONLY_RAR5_FILES_H_
