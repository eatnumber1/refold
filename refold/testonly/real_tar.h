// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes tar archives for tests with GNU tar and the programs that compress
// them.
#ifndef REFOLD_TESTONLY_REAL_TAR_H_
#define REFOLD_TESTONLY_REAL_TAR_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace refold {

struct TarMember {
  std::string name = {};
  std::string contents = {};
  // '0' for a file, '2' for a symbolic link, '5' for a directory.
  char type = '0';
  // If not 0, it is a file so long, which begins with the contents and has a
  // hole behind them.
  uint64_t sparse_size = 0;
};

// What GNU tar makes of files like these, in the `format` that its switch of
// that name takes. Two may have the same name: tar adds them one after the
// other.
std::string Tar(std::span<const TarMember> members,
                std::string_view format = "gnu");

// What "gzip", "bzip2", "xz" or "zstd" makes of the bytes on its standard
// input.
std::string Compressed(std::string_view bytes, std::string_view program);

}  // namespace refold

#endif  // REFOLD_TESTONLY_REAL_TAR_H_
