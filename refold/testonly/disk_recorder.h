// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a crash or a power cut may leave of a directory at any moment. A program
// that is linked with this has its own mkdirat, openat, pwrite, renameat2,
// unlinkat and fsync, which note what they change, and can be told to fail.
#ifndef REFOLD_TESTONLY_DISK_RECORDER_H_
#define REFOLD_TESTONLY_DISK_RECORDER_H_

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/functional/function_ref.h"

namespace refold {

// The files of a directory and all under it, by their paths from there.
using Files = std::map<std::string, std::string>;

// One change. A path is from the directory that is recorded on.
struct DiskChange {
  enum class Kind {
    kMakeDirectory,
    kCreate,
    kWrite,
    kRename,
    kUnlink,
    kSyncFile,
    kSyncDirectory,
  };
  Kind kind = Kind::kWrite;
  std::string path;
  // Of kRename, the new name.
  std::string to;
  // Of kWrite, always at the end.
  std::string bytes;
};

// One at a time, for a program with one thread. fsync does nothing but note it
// while there is one.
class DiskRecorder {
 public:
  // For what is under `directory`, a whole path without links. If `fail_at` is
  // given, the change of that number, from 0, fails with `error` and all after
  // it are done.
  explicit DiskRecorder(std::string directory,
                        std::optional<size_t> fail_at = std::nullopt,
                        int error = 0);
  ~DiskRecorder();
  DiskRecorder(const DiskRecorder &) = delete;
  DiskRecorder &operator=(const DiskRecorder &) = delete;

  const std::vector<DiskChange> &changes() const { return changes_; }

  // For the calls. Each returns whether to go on.
  static bool Note(DiskChange change);
  static std::optional<std::string> PathUnder(int directory, const char *path);
  static bool IsOn();

 private:
  std::string directory_;
  std::optional<size_t> fail_at_;
  int error_;
  std::vector<DiskChange> changes_;
};

// What a program finds after the first `count` of the changes to `before`, as
// long as the power does not fail. Without the files that ForEachCrash leaves
// out.
Files FilesAfter(const Files &before, const std::vector<DiskChange> &changes,
                 size_t count);

// Calls `visit` for what may be on the disk if the power fails after `count` of
// the changes, which began with `before` on it: a name is as it was after any
// change since its directory was synced last, whatever other names are, and a
// file that was not synced has its bytes, none of them, or zeros. Files at the
// top whose names begin with "new" are left out.
void ForEachCrash(const Files &before, const std::vector<DiskChange> &changes,
                  size_t count, absl::FunctionRef<void(const Files &)> visit);

}  // namespace refold

#endif  // REFOLD_TESTONLY_DISK_RECORDER_H_
