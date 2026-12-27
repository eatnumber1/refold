// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The file of a survey's records, one JSON object a line, which a later run
// goes on from (README.md, "The records").
#ifndef REFOLD_JOURNAL_H_
#define REFOLD_JOURNAL_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/syscalls.h"
#include "refold/survey.h"

namespace refold {

// A file, as it was when it was measured.
struct FileVersion {
  // Escaped, so that it is text.
  std::string path;
  uint64_t size = 0;
  int64_t modified_ns = 0;
};

// Thread-safe, but for its making and moving.
class Journal {
 public:
  // Goes on with the file at `path`, or makes it. A line that a crash cut
  // short at the end is removed. kFailedPrecondition if the file is not a
  // journal, or is one of other spacings. An empty `path` stands for a file
  // without a name in `directory`.
  static absl::StatusOr<std::unique_ptr<Journal>> Open(
      const std::string &path, const std::string &directory,
      std::span<const uint64_t> spacings);

  // Whether this version of the file is finished, with nothing to try again.
  bool IsFinished(const FileVersion &file) const;
  // The record of a block of this version, or null.
  absl::StatusOr<Json> FindBlock(const FileVersion &file, size_t block) const;

  absl::Status AddBlock(const FileVersion &file, size_t block,
                        const Json &record);
  // The archive's record ends it.
  absl::Status AddArchive(const FileVersion &file, const Json &record);

  // Gives each file's records of its last version: the archive's, null if it
  // is not finished, and then its blocks'.
  absl::Status ForEachArchive(
      absl::FunctionRef<void(const Json &archive)> on_archive,
      absl::FunctionRef<void(const Json &block)> on_block) const;

 private:
  struct Line {
    uint64_t offset = 0;
    size_t length = 0;
  };
  struct Entry {
    uint64_t size = 0;
    int64_t modified_ns = 0;
    // Of the archive's record; no length if there is none.
    Line archive;
    bool retry = false;
    absl::btree_map<size_t, Line> blocks;
  };

  explicit Journal(bedrock::FileDescriptor file) : file_(std::move(file)) {}

  absl::Status Load(std::span<const uint64_t> spacings);
  void Learn(const Json &line, Line place)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  absl::Status Append(const Json &line);
  absl::StatusOr<Json> Read(Line place) const;
  // Null if the file is not known in this version.
  const Entry *absl_nullable Find(const FileVersion &file) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  bedrock::FileDescriptor file_;
  mutable absl::Mutex mutex_;
  uint64_t end_ ABSL_GUARDED_BY(mutex_) = 0;
  absl::flat_hash_map<std::string, Entry> entries_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace refold

#endif  // REFOLD_JOURNAL_H_
