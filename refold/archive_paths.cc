// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/archive_paths.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"

namespace refold {
namespace {

std::string Joined(std::string_view directory, std::string_view name) {
  return absl::StrCat(directory, absl::EndsWith(directory, "/") ? "" : "/",
                      name);
}

bool IsArchiveName(std::string_view name) {
  constexpr std::string_view kExtensions[] = {
      ".7z",  ".zip",  ".rar",    ".tar", ".tar.gz",  ".tgz", ".tar.bz2",
      ".tbz", ".tbz2", ".tar.xz", ".txz", ".tar.zst", ".tzst"};
  return absl::c_any_of(kExtensions, [&](std::string_view extension) {
    return absl::EndsWithIgnoreCase(name, extension);
  });
}

// Adds the archives directly in `directory` to `found` and its directories to
// `pending`.
absl::Status ListDirectory(const std::string &directory,
                           std::vector<std::string> &found,
                           std::vector<std::string> &pending) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor fd,
                   bedrock::syscalls::openat(bedrock::DirFd::kCwd, directory,
                                             O_RDONLY | O_DIRECTORY));
  absl::FixedArray<char> buffer(size_t{64} * 1024);
  absl::Status status = absl::OkStatus();
  while (true) {
    ASSIGN_OR_RETURN(ssize_t count, bedrock::syscalls::getdents64(
                                        fd, buffer.data(), buffer.size()));
    if (count == 0) return status;
    RETURN_IF_ERROR(bedrock::ForEachDirent(
        std::span<const char>(buffer).first(static_cast<size_t>(count)),
        [&](uint64_t, std::string_view name) {
          absl::StatusOr<struct stat> stat =
              bedrock::syscalls::fstatat(fd, name, AT_SYMLINK_NOFOLLOW);
          if (!stat.ok()) {
            status.Update(stat.status());
          } else if (S_ISDIR(stat->st_mode)) {
            pending.push_back(Joined(directory, name));
          } else if (S_ISREG(stat->st_mode) && IsArchiveName(name)) {
            found.push_back(Joined(directory, name));
          }
        }));
  }
}

}  // namespace

ArchivePaths FindArchives(std::string_view path,
                          const bedrock::TerminationFlag &stop) {
  ArchivePaths found;
  absl::StatusOr<struct stat> stat =
      bedrock::syscalls::fstatat(bedrock::DirFd::kCwd, path, 0);
  // A path that cannot be read is left to whoever opens it.
  if (!stat.ok() || !S_ISDIR(stat->st_mode)) {
    found.paths.emplace_back(path);
    return found;
  }
  std::vector<std::string> pending = {std::string(path)};
  while (!pending.empty() && !stop.IsSet()) {
    std::string directory = std::move(pending.back());
    pending.pop_back();
    absl::Status status = ListDirectory(directory, found.paths, pending);
    if (!status.ok()) {
      found.errors.push_back(absl::StatusBuilder(std::move(status))
                             << "directory \""
                             << bedrock::EscapeBytes(directory) << "\"");
    }
  }
  absl::c_sort(found.paths);
  return found;
}

}  // namespace refold
