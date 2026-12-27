// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the 7z archives that a command line names.
#ifndef REFOLD_ARCHIVE_PATHS_H_
#define REFOLD_ARCHIVE_PATHS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"

namespace refold {

struct ArchivePaths {
  std::vector<std::string> paths;
  // Directories, or things of an unknown kind, that could not be read.
  std::vector<absl::Status> errors;
};

// `path` itself unless it is a directory; else every regular file below it
// whose name ends in ".7z", in any case, sorted. Symbolic links below `path`
// are not followed.
ArchivePaths FindArchives(std::string_view path);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_PATHS_H_
