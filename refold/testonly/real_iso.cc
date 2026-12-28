// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/real_iso.h"

#include <sys/wait.h>

#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/absl_check.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/testonly/test_archives.h"

namespace refold {

std::string Iso(std::span<const IsoMember> members,
                std::vector<std::string> switches) {
  absl::StatusOr<std::string> directory =
      bedrock::MakeTempDirectory(::testing::TempDir(), "iso");
  ABSL_CHECK_OK(directory);
  std::string files = absl::StrCat(*directory, "/files");
  for (const IsoMember &member : members) {
    std::filesystem::path path = absl::StrCat(files, "/", member.name);
    std::filesystem::create_directories(path.parent_path());
    ABSL_CHECK_OK(bedrock::WriteStringToFile(path.string(), member.contents));
  }
  // The pinned loader runs it, with the libraries beside it, so nothing of the
  // host does. It has no environment, from which it takes switches.
  std::string programs = TestFilePath("iso_programs");
  std::string loader = absl::StrCat(programs, "/ld-linux-x86-64.so.2");
  std::vector<std::string> argv = {loader, "--library-path", programs,
                                   absl::StrCat(programs, "/genisoimage"),
                                   "-quiet"};
  argv.insert(argv.end(), switches.begin(), switches.end());
  argv.push_back(files);
  absl::StatusOr<bedrock::ProgramRun> run = bedrock::RunProgram(
      loader, argv, bedrock::Capture::kStdout, {.replace_environment = true});
  ABSL_CHECK_OK(run);
  ABSL_CHECK(WIFEXITED(run->wait_status) && WEXITSTATUS(run->wait_status) == 0)
      << run->wait_status;
  std::filesystem::remove_all(*directory);
  return std::move(run->output);
}

}  // namespace refold
