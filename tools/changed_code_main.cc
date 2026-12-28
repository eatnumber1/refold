// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of changed_code.bzl:
//
//   changed_code link OUT LLVM_LINK FILE...
//
// links those of the files that are bitcode. What is not was assembly.
//
//   changed_code compare OUT LLVM_DIS NOW [BEFORE FUNCTION... - FUNCTION...]
//
// writes what changed of the functions before the `-`. Those behind it may
// change. Without BEFORE it compares all functions of NOW with themselves.
#include <fcntl.h>
#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/changed_code.h"
#include "tools/output_file.h"

namespace refold {
namespace {

absl::StatusOr<std::string> Run(std::span<const std::string> command) {
  ASSIGN_OR_RETURN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(command[0], command, bedrock::Capture::kStdout));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return absl::InternalError(absl::StrCat(command[0], " failed"));
  }
  return run.output;
}

absl::StatusOr<bool> IsBitcode(const std::string &path) {
  constexpr std::string_view kMagic = "BC\xc0\xde";
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string contents, bedrock::ReadAll(file));
  return absl::StartsWith(contents, kMagic);
}

absl::Status Link(const std::string &out, const std::string &llvm_link,
                  std::span<char *const> files) {
  std::vector<std::string> command = {llvm_link, "-o", out};
  for (const char *file : files) {
    ASSIGN_OR_RETURN(bool is_bitcode, IsBitcode(file));
    if (is_bitcode) command.emplace_back(file);
  }
  return Run(command).status();
}

absl::StatusOr<std::string> TextOf(const std::string &llvm_dis,
                                   const std::string &module) {
  const std::array<std::string, 4> kCommand = {llvm_dis, module, "-o", "-"};
  return Run(kCommand);
}

absl::Status Compare(const std::string &out, const std::string &llvm_dis,
                     std::span<char *const> arguments) {
  ASSIGN_OR_RETURN(std::string now, TextOf(llvm_dis, arguments[0]));
  if (arguments.size() == 1) {
    ASSIGN_OR_RETURN(std::vector<std::string> functions, FunctionsIn(now));
    if (functions.empty()) return absl::NotFoundError("There is no function.");
    ASSIGN_OR_RETURN(std::string changes, ChangedCode(now, now, functions, {}));
    return WriteOutputFile(out, changes);
  }
  ASSIGN_OR_RETURN(std::string before, TextOf(llvm_dis, arguments[1]));
  std::array<std::vector<std::string>, 2> functions;
  size_t list = 0;
  for (std::string_view name : arguments.subspan(2)) {
    if (name == "-" && list == 0) {
      list = 1;
    } else {
      functions.at(list).emplace_back(name);
    }
  }
  ASSIGN_OR_RETURN(std::string changes,
                   ChangedCode(before, now, functions[0], functions[1]));
  return WriteOutputFile(out, changes);
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  std::string_view step = arguments.empty() ? "" : arguments[0];
  if (arguments.size() < 4 || (step != "link" && step != "compare")) {
    absl::FPrintF(stderr,
                  "usage: changed_code link OUT LLVM_LINK FILE...\n"
                  "       changed_code compare OUT LLVM_DIS NOW "
                  "[BEFORE FUNCTION... - FUNCTION...]\n");
    return 2;
  }
  absl::Status status = (step == "link" ? refold::Link : refold::Compare)(
      arguments[1], arguments[2], arguments.subspan(3));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "changed_code: %s\n", status.ToString());
  return 1;
}
