// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes tar archives for tests.
#ifndef REFOLD_TESTONLY_FAKE_TAR_H_
#define REFOLD_TESTONLY_FAKE_TAR_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace refold {

struct FakeTarMember {
  std::string name = {};
  std::string contents = {};
  // '0' for a file, '2' for a symbolic link, '5' for a directory.
  char type = '0';
  // If not 0, it is a sparse file so long, which begins with the contents.
  uint64_t sparse_size = 0;
};

std::string FakeTar(std::span<const FakeTarMember> members);

// The bytes packed by "gzip", "bzip2", "xz" or "zstd", as libarchive does it.
std::string Compressed(std::string_view bytes, const std::string &program);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_TAR_H_
