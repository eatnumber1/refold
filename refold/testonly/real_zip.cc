// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/real_zip.h"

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
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using bedrock::DirFd;

// Runs a program in a directory. It is static, and has no environment but the
// time zone, so nothing of the machine is in what it writes, and where a
// coverage build is to write its report, which is else in the directory.
void Run(std::string_view program, std::vector<std::string> arguments,
         std::string_view directory, std::string_view input) {
  absl::StatusOr<std::string> root = bedrock::syscalls::getcwd();
  ABSL_CHECK_OK(root);
  std::string path = absl::StrCat(
      *root, "/", TestFilePath(absl::StrCat("zip_programs/", program)));
  arguments.insert(arguments.begin(), path);
  const std::vector<std::pair<std::string, std::string>> environment = {
      {"TZ", "UTC0"}, {"LLVM_PROFILE_FILE", "/dev/null"}};
  absl::StatusOr<bedrock::ProgramRun> run =
      bedrock::RunProgram(path, arguments, bedrock::Capture::kOutput,
                          {.directory = directory,
                           .environment = environment,
                           .replace_environment = true,
                           .input = input});
  ABSL_CHECK_OK(run);
  ABSL_CHECK(WIFEXITED(run->wait_status) && WEXITSTATUS(run->wait_status) == 0)
      << program << ": " << run->output;
}

void Create(const std::string &path, const ZippedFile &member) {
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

}  // namespace

std::string Zip(std::span<const ZippedFile> members, ZipProgram program,
                const std::vector<std::string> &switches,
                std::string_view input) {
  absl::StatusOr<std::string> directory = bedrock::syscalls::mkdtemp(
      absl::StrCat(::testing::TempDir(), "/zip.XXXXXX"));
  ABSL_CHECK_OK(directory);
  std::string files = absl::StrCat(*directory, "/files");
  std::string archive = absl::StrCat(*directory, "/archive.zip");
  ABSL_CHECK_OK(bedrock::syscalls::mkdirat(DirFd::kCwd, files, 0755));
  std::vector<std::string> arguments = {"-q"};
  if (program == ZipProgram::k7Zip) {
    // More threads could split the streams in another way on another machine.
    arguments = {"a", "-tzip", "-bso0", "-bsp0", "-mmt=1"};
  }
  arguments.insert(arguments.end(), switches.begin(), switches.end());
  arguments.push_back("../archive.zip");
  for (const ZippedFile &member : members) {
    Create(absl::StrCat(files, "/", member.name), member);
    arguments.push_back(member.name);
  }
  // A directory's changes with each file that is made in it.
  for (const ZippedFile &member : members) {
    SetTime(absl::StrCat(files, "/", member.name));
  }
  Run(program == ZipProgram::k7Zip ? "7zz" : "zip", std::move(arguments), files,
      input);
  if (program == ZipProgram::kTorrentZip) {
    // The last two keep it from writing logs.
    Run("trrntzip", {"-q", "-l", "-e", "archive.zip"}, *directory, "");
  }
  absl::StatusOr<std::string> bytes = bedrock::ReadFileToString(archive);
  ABSL_CHECK_OK(bytes);
  // It ends well whatever happened.
  ABSL_CHECK(program != ZipProgram::kTorrentZip ||
             absl::StrContains(*bytes, "TORRENTZIPPED-"));

  for (size_t i = members.size(); i > 0; --i) {
    const std::string &name = members[i - 1].name;
    ABSL_CHECK_OK(
        bedrock::syscalls::unlinkat(DirFd::kCwd, absl::StrCat(files, "/", name),
                                    name.ends_with('/') ? AT_REMOVEDIR : 0));
  }
  ABSL_CHECK_OK(bedrock::syscalls::unlinkat(DirFd::kCwd, archive, 0));
  for (const std::string &empty : {files, *directory}) {
    ABSL_CHECK_OK(
        bedrock::syscalls::unlinkat(DirFd::kCwd, empty, AT_REMOVEDIR));
  }
  return *std::move(bytes);
}

}  // namespace refold
