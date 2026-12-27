// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/real_tar.h"

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/absl_check.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

// What a program writes to its standard output. The pinned loader runs it, with
// the libraries beside it, so nothing of the host does. It has no environment:
// some of these programs take switches from there.
std::string OutputOf(std::string_view program,
                     std::span<const std::string> arguments,
                     std::string_view input) {
  std::string directory = TestFilePath("tar_programs");
  std::string loader = absl::StrCat(directory, "/ld-linux-x86-64.so.2");
  std::vector<std::string> argv = {loader, "--library-path", directory,
                                   absl::StrCat(directory, "/", program)};
  argv.insert(argv.end(), arguments.begin(), arguments.end());
  absl::StatusOr<bedrock::ProgramRun> run =
      bedrock::RunProgram(loader, argv, bedrock::Capture::kStdout,
                          {.replace_environment = true, .input = input});
  ABSL_CHECK_OK(run);
  ABSL_CHECK(WIFEXITED(run->wait_status) && WEXITSTATUS(run->wait_status) == 0)
      << program << ": " << run->wait_status;
  return std::move(run->output);
}

void Create(const std::string &path, const TarMember &member) {
  switch (member.type) {
    case '2':
      ABSL_CHECK_OK(
          bedrock::syscalls::symlinkat("target", bedrock::DirFd::kCwd, path));
      return;
    case '5':
      ABSL_CHECK_OK(
          bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, path, 0755));
      return;
    default:
      ABSL_CHECK_EQ(member.type, '0');
  }
  ABSL_CHECK_OK(bedrock::WriteStringToFile(path, member.contents));
  if (member.sparse_size > 0) {
    ABSL_CHECK_OK(bedrock::syscalls::truncate(
        path, static_cast<off_t>(member.sparse_size)));
  }
}

}  // namespace

std::string Tar(std::span<const TarMember> members, std::string_view format) {
  absl::StatusOr<std::string> directory = bedrock::syscalls::mkdtemp(
      absl::StrCat(::testing::TempDir(), "/tar.XXXXXX"));
  ABSL_CHECK_OK(directory);
  std::string archive = absl::StrCat(*directory, "/archive");
  std::string files = absl::StrCat(*directory, "/files");
  ABSL_CHECK_OK(bedrock::syscalls::mkdirat(bedrock::DirFd::kCwd, files, 0755));
  for (const TarMember &member : members) {
    std::string path = absl::StrCat(files, "/", member.name);
    Create(path, member);
    std::vector<std::string> arguments = {"--append",
                                          "--file",
                                          archive,
                                          "--directory",
                                          files,
                                          absl::StrCat("--format=", format),
                                          "--mtime=@1700000000",
                                          "--owner=0",
                                          "--group=0",
                                          "--numeric-owner",
                                          "--mode=0644"};
    // Not every format has a way to write holes.
    if (member.sparse_size > 0) arguments.push_back("--sparse");
    arguments.insert(arguments.end(), {"--", member.name});
    OutputOf("tar", arguments, "");
    ABSL_CHECK_OK(bedrock::syscalls::unlinkat(
        bedrock::DirFd::kCwd, path, member.type == '5' ? AT_REMOVEDIR : 0));
  }
  absl::StatusOr<std::string> bytes = bedrock::ReadFileToString(archive);
  ABSL_CHECK_OK(bytes);
  ABSL_CHECK_OK(bedrock::syscalls::unlinkat(bedrock::DirFd::kCwd, archive, 0));
  for (const std::string &empty : {files, *directory}) {
    ABSL_CHECK_OK(
        bedrock::syscalls::unlinkat(bedrock::DirFd::kCwd, empty, AT_REMOVEDIR));
  }
  return *std::move(bytes);
}

std::string Compressed(std::string_view bytes, std::string_view program) {
  return OutputOf(program, std::vector<std::string>{"--stdout"}, bytes);
}

}  // namespace refold
