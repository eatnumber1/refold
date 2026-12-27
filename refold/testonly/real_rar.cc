// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/real_rar.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <time.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/absl_check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/rar_archive.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using bedrock::DirFd;

// Runs rar in a directory, with the pinned loader and the libraries beside it,
// so nothing of the host does.
void RunRar(std::vector<std::string> arguments, std::string_view directory) {
  absl::StatusOr<std::string> root = bedrock::syscalls::getcwd();
  ABSL_CHECK_OK(root);
  std::string programs = absl::StrCat(*root, "/", TestFilePath("rar_programs"));
  std::string loader = absl::StrCat(programs, "/ld-linux-x86-64.so.2");
  arguments.insert(arguments.begin(), {loader, "--library-path", programs,
                                       absl::StrCat(programs, "/rar")});
  const std::vector<std::pair<std::string, std::string>> environment = {
      {"TZ", "UTC0"}};
  absl::StatusOr<bedrock::ProgramRun> run =
      bedrock::RunProgram(loader, arguments, bedrock::Capture::kOutput,
                          {.directory = directory,
                           .environment = environment,
                           .replace_environment = true,
                           .input = ""});
  ABSL_CHECK_OK(run);
  ABSL_CHECK(WIFEXITED(run->wait_status) && WEXITSTATUS(run->wait_status) == 0)
      << run->output;
}

void Create(const std::string &path, const RarredFile &member) {
  if (member.name.ends_with('/')) {
    ABSL_CHECK_OK(bedrock::syscalls::mkdirat(DirFd::kCwd, path, 0755));
  } else {
    ABSL_CHECK_OK(bedrock::WriteStringToFile(path, member.contents));
  }
}

void SetTime(const std::string &path) {
  // 2001-02-03 04:05:06 UTC.
  constexpr timespec kTime = {.tv_sec = 981'173'106, .tv_nsec = 0};
  ABSL_CHECK_OK(bedrock::syscalls::utimensat(
      DirFd::kCwd, path, std::array{kTime, kTime}.data(), 0));
}

std::string Take(const std::string &path) {
  absl::StatusOr<std::string> bytes = bedrock::ReadFileToString(path);
  ABSL_CHECK_OK(bytes);
  ABSL_CHECK_OK(bedrock::syscalls::unlinkat(DirFd::kCwd, path, 0));
  return *std::move(bytes);
}

// The archive or its volumes in their order.
std::vector<std::string> Make(std::span<const RarredFile> members, int format,
                              const std::vector<std::string> &switches) {
  absl::StatusOr<std::string> directory = bedrock::syscalls::mkdtemp(
      absl::StrCat(::testing::TempDir(), "/rar.XXXXXX"));
  ABSL_CHECK_OK(directory);
  std::string files = absl::StrCat(*directory, "/files");
  ABSL_CHECK_OK(bedrock::syscalls::mkdirat(DirFd::kCwd, files, 0755));
  for (const RarredFile &member : members) {
    Create(absl::StrCat(files, "/", member.name), member);
  }
  // A directory's changes with each file that is made in it.
  for (const RarredFile &member : members) {
    SetTime(absl::StrCat(files, "/", member.name));
  }
  // Those that follow one another with the same switches are added together.
  for (size_t begin = 0; begin < members.size();) {
    // Without the machine's configuration, in one thread, and in this order.
    // -r- keeps a directory from bringing its files.
    std::vector<std::string> arguments = {
        "a",   "-idq", "-cfg-",
        "-y",  "-mt1", "-ds",
        "-r-", "-m0",  absl::StrCat("-ma", format)};
    arguments.insert(arguments.end(), switches.begin(), switches.end());
    const std::vector<std::string> &own = members[begin].switches;
    arguments.insert(arguments.end(), own.begin(), own.end());
    arguments.insert(arguments.end(), {"--", "../archive.rar"});
    for (; begin < members.size() && members[begin].switches == own; ++begin) {
      std::string_view name = members[begin].name;
      if (name.ends_with('/')) name.remove_suffix(1);
      arguments.emplace_back(name);
    }
    RunRar(std::move(arguments), files);
  }

  std::vector<std::string> made;
  std::string whole = absl::StrCat(*directory, "/archive.rar");
  if (bedrock::ReadFileToString(whole).ok()) {
    made.push_back(Take(whole));
  } else {
    // The numbers are as long as the last of them.
    int digits = 1;
    auto path_of = [&](size_t number) {
      return absl::StrFormat("%s/archive.part%0*d.rar", *directory, digits,
                             number);
    };
    while (!bedrock::ReadFileToString(path_of(1)).ok()) {
      ++digits;
      ABSL_CHECK_LT(digits, 6);
    }
    while (bedrock::ReadFileToString(path_of(made.size() + 1)).ok()) {
      made.push_back(Take(path_of(made.size() + 1)));
    }
  }
  for (size_t i = members.size(); i > 0; --i) {
    const std::string &name = members[i - 1].name;
    ABSL_CHECK_OK(
        bedrock::syscalls::unlinkat(DirFd::kCwd, absl::StrCat(files, "/", name),
                                    name.ends_with('/') ? AT_REMOVEDIR : 0));
  }
  for (const std::string &empty : {files, *directory}) {
    ABSL_CHECK_OK(
        bedrock::syscalls::unlinkat(DirFd::kCwd, empty, AT_REMOVEDIR));
  }
  return made;
}

}  // namespace

std::string Rar(std::span<const RarredFile> members, int format,
                const std::vector<std::string> &switches) {
  std::vector<std::string> files = Make(members, format, switches);
  ABSL_CHECK_EQ(files.size(), 1);
  return std::move(files.front());
}

std::vector<std::string> RarVolumes(std::span<const RarredFile> members,
                                    int format, size_t bytes,
                                    const std::vector<std::string> &switches) {
  std::vector<std::string> all = switches;
  all.push_back(absl::StrCat("-v", bytes, "b"));
  return Make(members, format, all);
}

void InvertRarredFile(size_t member, std::string &archive) {
  absl::StatusOr<RarArchive> read = ReadRarVolume(*InMemory(archive));
  ABSL_CHECK_OK(read);
  const RarMember::Part &part = read->members.at(member).parts.at(0);
  for (uint64_t i = 0; i < part.size; ++i)
    archive.at(part.offset + i) ^= '\xFF';
}

}  // namespace refold
