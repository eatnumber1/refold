// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes zip archives for tests with the programs that people make them with.
#ifndef REFOLD_TESTONLY_REAL_ZIP_H_
#define REFOLD_TESTONLY_REAL_ZIP_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace refold {

struct ZippedFile {
  // That of a directory ends in a slash. One in a directory comes after it.
  std::string name = {};
  std::string contents = {};
};

// kInfoZip is the zip of Linux, and kTorrentZip TorrentZip's own trrntzip.
enum class ZipProgram : uint8_t { kInfoZip, k7Zip, kTorrentZip };

// What the program makes of files like these. Info-ZIP leaves them in this
// order, and the others have their own. The `switches` are the program's, or
// Info-ZIP's for TorrentZip, which rewrites a zip of Info-ZIP's. `input` is
// what the program reads on its standard input, such as a comment.
std::string Zip(std::span<const ZippedFile> members, ZipProgram program,
                const std::vector<std::string> &switches = {},
                std::string_view input = "");

}  // namespace refold

#endif  // REFOLD_TESTONLY_REAL_ZIP_H_
