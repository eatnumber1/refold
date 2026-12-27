// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/disk_recorder.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/strings/str_cat.h"

namespace refold {
namespace {

DiskRecorder *current = nullptr;

using Kind = DiskChange::Kind;

std::string ParentOf(std::string_view path) {
  size_t slash = path.rfind('/');
  return std::string(slash == std::string_view::npos ? "."
                                                     : path.substr(0, slash));
}
bool IsLeftOut(std::string_view path) {
  return path.starts_with("new") && path.find('/') == std::string_view::npos;
}

// What a name may be of: nothing, or a file by its number.
using Names = std::map<std::string, std::vector<std::optional<size_t>>>;

struct Disk {
  Disk(const Files &before, const std::vector<DiskChange> &changes,
       size_t count) {
    for (const auto &[path, bytes] : before) {
      contents.push_back(bytes);
      is_synced.push_back(true);
      names[path] = {contents.size() - 1};
    }
    for (size_t i = 0; i < count; ++i) Apply(changes[i]);
  }

  // By name, what it may be of, of which the last is what it is now. One that
  // has only one is synced.
  Names names;
  // The same of directories: whether each may be missing.
  std::map<std::string, bool> may_miss;
  std::vector<std::string> contents;
  std::vector<bool> is_synced;

  std::optional<size_t> Now(const std::string &path) const {
    auto found = names.find(path);
    if (found == names.end()) return std::nullopt;
    return found->second.back();
  }
  void Name(const std::string &path, std::optional<size_t> file) {
    std::vector<std::optional<size_t>> &may_be = names[path];
    if (may_be.empty()) may_be.push_back(std::nullopt);
    may_be.push_back(file);
  }
  void Apply(const DiskChange &change) {
    switch (change.kind) {
      case Kind::kMakeDirectory:
        may_miss.try_emplace(change.path, true);
        return;
      case Kind::kCreate:
        contents.emplace_back();
        is_synced.push_back(false);
        Name(change.path, contents.size() - 1);
        return;
      case Kind::kWrite: {
        std::optional<size_t> file = Now(change.path);
        if (!file.has_value()) return;
        contents[*file] += change.bytes;
        is_synced[*file] = false;
        return;
      }
      case Kind::kSyncFile: {
        std::optional<size_t> file = Now(change.path);
        if (file.has_value()) is_synced[*file] = true;
        return;
      }
      case Kind::kRename: {
        std::optional<size_t> file = Now(change.path);
        Name(change.path, std::nullopt);
        Name(change.to, file);
        return;
      }
      case Kind::kUnlink:
        Name(change.path, std::nullopt);
        return;
      case Kind::kSyncDirectory:
        for (auto &[path, may_be] : names) {
          if (ParentOf(path) == change.path) may_be = {may_be.back()};
        }
        for (auto &[path, may] : may_miss) {
          if (ParentOf(path) == change.path) may = false;
        }
        return;
    }
  }
};

}  // namespace

DiskRecorder::DiskRecorder(std::string directory, std::optional<size_t> fail_at,
                           int error)
    : directory_(std::move(directory)), fail_at_(fail_at), error_(error) {
  current = this;
}
DiskRecorder::~DiskRecorder() { current = nullptr; }

bool DiskRecorder::IsOn() { return current != nullptr; }

bool DiskRecorder::Note(DiskChange change) {
  if (current->fail_at_ == current->changes_.size()) {
    current->fail_at_.reset();
    errno = current->error_;
    return false;
  }
  current->changes_.push_back(std::move(change));
  return true;
}

std::optional<std::string> DiskRecorder::PathUnder(int directory,
                                                   const char *path) {
  if (current == nullptr) return std::nullopt;
  std::string whole = path;
  if (!whole.starts_with('/')) {
    if (directory == AT_FDCWD) return std::nullopt;
    std::array<char, 4096> link;
    ssize_t size = ::readlink(absl::StrCat("/proc/self/fd/", directory).c_str(),
                              link.data(), link.size());
    if (size < 0) return std::nullopt;
    std::string_view of_directory(link.data(), static_cast<size_t>(size));
    whole = whole.empty() || whole == "."
                ? std::string(of_directory)
                : absl::StrCat(of_directory, "/", whole);
  }
  if (whole == current->directory_) return ".";
  if (!whole.starts_with(current->directory_ + "/")) return std::nullopt;
  return whole.substr(current->directory_.size() + 1);
}

Files FilesAfter(const Files &before, const std::vector<DiskChange> &changes,
                 size_t count) {
  Disk disk(before, changes, count);
  Files files;
  for (const auto &[path, may_be] : disk.names) {
    if (may_be.back().has_value() && !IsLeftOut(path)) {
      files[path] = disk.contents[*may_be.back()];
    }
  }
  return files;
}

void ForEachCrash(const Files &before, const std::vector<DiskChange> &changes,
                  size_t count, absl::FunctionRef<void(const Files &)> visit) {
  Disk disk(before, changes, count);
  std::vector<std::string> directories;
  for (const auto &[path, may] : disk.may_miss) {
    if (may) directories.push_back(path);
  }
  std::vector<std::pair<std::string, std::vector<std::optional<size_t>>>> names;
  for (const auto &[path, may_be] : disk.names) {
    if (IsLeftOut(path)) continue;
    std::set<std::optional<size_t>> each(may_be.begin(), may_be.end());
    names.emplace_back(path, std::vector(each.begin(), each.end()));
  }
  // One choice after another, as the digits of a number.
  std::vector<size_t> choice(names.size() + directories.size());
  Files files;
  auto with_contents =
      [&](auto &self,
          std::vector<std::pair<std::string, size_t>> &open) -> void {
    if (open.empty()) {
      visit(files);
      return;
    }
    auto [path, file] = open.back();
    open.pop_back();
    const std::string &bytes = disk.contents[file];
    for (const std::string &left :
         {bytes, std::string(), std::string(bytes.size(), '\0')}) {
      files[path] = left;
      self(self, open);
    }
    open.emplace_back(path, file);
  };
  for (bool is_more = true; is_more;) {
    std::set<std::string> missing;
    for (size_t i = 0; i < directories.size(); ++i) {
      if (choice[names.size() + i] == 1) missing.insert(directories[i]);
    }
    files.clear();
    std::vector<std::pair<std::string, size_t>> open;
    for (size_t i = 0; i < names.size(); ++i) {
      const auto &[path, may_be] = names[i];
      std::optional<size_t> file = may_be[choice[i]];
      if (!file.has_value() || missing.contains(ParentOf(path))) continue;
      files[path] = disk.contents[*file];
      if (!disk.is_synced[*file]) open.emplace_back(path, *file);
    }
    with_contents(with_contents, open);

    is_more = false;
    for (size_t i = 0; i < choice.size() && !is_more; ++i) {
      size_t most = i < names.size() ? names[i].second.size() : 2;
      choice[i] = (choice[i] + 1) % most;
      is_more = choice[i] != 0;
    }
  }
}

}  // namespace refold

using refold::DiskChange;
using refold::DiskRecorder;

// In place of those of the C library, for the whole program.
extern "C" {

int mkdirat(int directory, const char *path, mode_t mode) noexcept {
  std::optional<std::string> under = DiskRecorder::PathUnder(directory, path);
  if (under.has_value() && ::faccessat(directory, path, F_OK, 0) != 0 &&
      !DiskRecorder::Note({.kind = DiskChange::Kind::kMakeDirectory,
                           .path = *under,
                           .to = "",
                           .bytes = ""})) {
    return -1;
  }
  return static_cast<int>(::syscall(SYS_mkdirat, directory, path, mode));
}

int openat(int directory, const char *path, int flags, ...) {
  mode_t mode = 0;
  if ((flags & (O_CREAT | O_TMPFILE)) != 0) {
    va_list arguments;
    va_start(arguments, flags);
    mode = va_arg(arguments, mode_t);
    va_end(arguments);
  }
  if ((flags & O_CREAT) != 0) {
    std::optional<std::string> under = DiskRecorder::PathUnder(directory, path);
    if (under.has_value() && ::faccessat(directory, path, F_OK, 0) != 0 &&
        !DiskRecorder::Note({.kind = DiskChange::Kind::kCreate,
                             .path = *under,
                             .to = "",
                             .bytes = ""})) {
      return -1;
    }
  }
  return static_cast<int>(::syscall(SYS_openat, directory, path, flags, mode));
}

ssize_t pwrite(int file, const void *bytes, size_t count, off_t offset) {
  std::optional<std::string> under = DiskRecorder::PathUnder(file, "");
  if (under.has_value() &&
      !DiskRecorder::Note(
          {.kind = DiskChange::Kind::kWrite,
           .path = *under,
           .to = "",
           .bytes = std::string(static_cast<const char *>(bytes), count)})) {
    return -1;
  }
  return ::syscall(SYS_pwrite64, file, bytes, count, offset);
}

int renameat2(int directory, const char *path, int to_directory, const char *to,
              unsigned int flags) noexcept {
  std::optional<std::string> under = DiskRecorder::PathUnder(directory, path);
  std::optional<std::string> to_under =
      DiskRecorder::PathUnder(to_directory, to);
  if (under.has_value() && to_under.has_value() &&
      !DiskRecorder::Note({.kind = DiskChange::Kind::kRename,
                           .path = *under,
                           .to = *to_under,
                           .bytes = ""})) {
    return -1;
  }
  return static_cast<int>(
      ::syscall(SYS_renameat2, directory, path, to_directory, to, flags));
}

int unlinkat(int directory, const char *path, int flags) noexcept {
  std::optional<std::string> under = DiskRecorder::PathUnder(directory, path);
  if (under.has_value() &&
      ::faccessat(directory, path, F_OK, AT_SYMLINK_NOFOLLOW) == 0 &&
      !DiskRecorder::Note({.kind = DiskChange::Kind::kUnlink,
                           .path = *under,
                           .to = "",
                           .bytes = ""})) {
    return -1;
  }
  return static_cast<int>(::syscall(SYS_unlinkat, directory, path, flags));
}

int fsync(int file) {
  if (!DiskRecorder::IsOn())
    return static_cast<int>(::syscall(SYS_fsync, file));
  std::optional<std::string> under = DiskRecorder::PathUnder(file, "");
  struct stat stat;
  if (under.has_value() && ::fstat(file, &stat) == 0 &&
      !DiskRecorder::Note({.kind = S_ISDIR(stat.st_mode)
                                       ? DiskChange::Kind::kSyncDirectory
                                       : DiskChange::Kind::kSyncFile,
                           .path = *under,
                           .to = "",
                           .bytes = ""})) {
    return -1;
  }
  return 0;
}

}  // extern "C"
