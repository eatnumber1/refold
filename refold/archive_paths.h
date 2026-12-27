// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the archives that a command line names.
#ifndef REFOLD_ARCHIVE_PATHS_H_
#define REFOLD_ARCHIVE_PATHS_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "bedrock/termination_signals.h"

namespace refold {

struct ArchivePaths {
  std::vector<std::string> paths;
  // Directories, or things of an unknown kind, that could not be read.
  std::vector<absl::Status> errors;
};

// `path` itself unless it is a directory; else every regular file below it
// whose name ends in ".7z" or ".zip", in any case, sorted. Symbolic links below
// `path` are not followed. The search ends early, with what it has found, soon
// after `stop` is set.
ArchivePaths FindArchives(std::string_view path,
                          const bedrock::TerminationFlag &stop);

}  // namespace refold

#endif  // REFOLD_ARCHIVE_PATHS_H_
