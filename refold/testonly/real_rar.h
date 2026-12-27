// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes rar archives for tests with RARLAB's own rar.
#ifndef REFOLD_TESTONLY_REAL_RAR_H_
#define REFOLD_TESTONLY_REAL_RAR_H_

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace refold {

struct RarredFile {
  // That of a directory ends in a slash. One in a directory comes after it.
  std::string name = {};
  std::string contents = {};
  // rar's, for this member: "-m0" to "-m5" or "-psecret". Those without one of
  // the first are stored.
  std::vector<std::string> switches = {};
};

// What rar makes of files like these in `format`, 4 or 5, with its `switches`
// such as "-s" for a solid archive. It keeps their order, but directories are
// the last of the members that have the same switches.
std::string Rar(std::span<const RarredFile> members, int format,
                const std::vector<std::string> &switches = {});

// Volumes of so many bytes. All members have the same switches.
std::vector<std::string> RarVolumes(
    std::span<const RarredFile> members, int format, size_t bytes,
    const std::vector<std::string> &switches = {});

// Inverts all that the archive, which is no volume, holds of a member's
// contents. They are numbered as RarArchive has them.
void InvertRarredFile(size_t member, std::string &archive);

}  // namespace refold

#endif  // REFOLD_TESTONLY_REAL_RAR_H_
