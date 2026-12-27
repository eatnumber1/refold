// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Does the steps of a run_in_directory (run_in_directory.bzl): files are put
// into an empty directory, and programs run in it, without a shell and with an
// environment that is the same on every machine.
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

// What every file and directory gets: 2001-02-03 04:05:06 UTC.
constexpr timespec kTime = {.tv_sec = 981173106, .tv_nsec = 0};

class Runner {
 public:
  // `root` is where the build runs programs, and `out` and `directory` are
  // paths from there.
  Runner(std::string root, std::string_view out, std::string_view directory)
      : root_(std::move(root)),
        out_(absl::StrCat(root_, "/", out)),
        directory_(absl::StrCat(root_, "/", directory)) {}

  absl::Status Do(std::span<const std::string> step) {
    std::string_view name = step[0];
    std::span<const std::string> rest = step.subspan(1);
    if (name == "run" && !rest.empty()) return Run(rest);
    if (name == "mkdir" && rest.size() == 1) return MakeDirectory(rest[0]);
    if (name == "keep" && rest.size() == 1) return Keep(rest[0]);
    if (rest.size() == 2) {
      if (name == "env") {
        environment_.emplace_back(rest[0], Expanded(rest[1]));
        return absl::OkStatus();
      }
      if (name == "write") return Write(rest[0], rest[1]);
      if (name == "expect") return Expect(rest[0], rest[1]);
      if (name == "copy") {
        ASSIGN_OR_RETURN(std::string contents,
                         bedrock::ReadFileToString(rest[1]));
        return Write(rest[0], contents);
      }
    }
    if (name == "split" && rest.size() == 3) return Split(rest);
    return absl::InvalidArgumentError(absl::StrCat("not a step: ", name));
  }

 private:
  std::string Expanded(std::string_view argument) const {
    return absl::StrReplaceAll(argument, {{"{out}", out_}, {"{root}", root_}});
  }

  static absl::Status SetTime(const std::string &path) {
    return bedrock::syscalls::utimensat(bedrock::DirFd::kCwd, path,
                                        std::array{kTime, kTime}.data(), 0);
  }

  absl::Status MakeDirectory(std::string_view name) const {
    std::string path = absl::StrCat(directory_, "/", name);
    RETURN_IF_ERROR(bedrock::syscalls::mkdir(path, 0755));
    return SetTime(path);
  }

  absl::Status Write(std::string_view name, std::string_view contents) const {
    std::string path = absl::StrCat(directory_, "/", name);
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, contents));
    RETURN_IF_ERROR(bedrock::syscalls::chmod(path, 0644));
    return SetTime(path);
  }

  absl::Status Keep(std::string_view name) const {
    ASSIGN_OR_RETURN(
        std::string contents,
        bedrock::ReadFileToString(absl::StrCat(directory_, "/", name)));
    return bedrock::WriteStringToFile(out_, contents);
  }

  // PREFIX FILE BYTES
  absl::Status Split(std::span<const std::string> rest) const {
    uint64_t size = 0;
    if (!absl::SimpleAtoi(rest[2], &size) || size == 0) {
      return absl::InvalidArgumentError(absl::StrCat("not a size: ", rest[2]));
    }
    ASSIGN_OR_RETURN(std::string contents, bedrock::ReadFileToString(rest[1]));
    size_t part = 0;
    for (size_t at = 0; at < contents.size(); at += size) {
      RETURN_IF_ERROR(Write(absl::StrFormat("%s%03d", rest[0], part++),
                            std::string_view(contents).substr(at, size)));
    }
    return absl::OkStatus();
  }

  // FILE TEXT
  absl::Status Expect(std::string_view file, std::string_view text) const {
    ASSIGN_OR_RETURN(std::string contents,
                     bedrock::ReadFileToString(Expanded(file)));
    if (absl::StrContains(contents, text)) return absl::OkStatus();
    return absl::InternalError(absl::StrCat(file, " has no ", text));
  }

  absl::Status Run(std::span<const std::string> command) const {
    std::vector<std::string> arguments;
    for (const std::string &argument : command) {
      arguments.push_back(Expanded(argument));
    }
    arguments[0] = absl::StrCat(root_, "/", arguments[0]);
    ASSIGN_OR_RETURN(
        bedrock::ProgramRun run,
        bedrock::RunProgram(arguments[0], arguments, bedrock::Capture::kOutput,
                            {.directory = directory_,
                             .environment = environment_,
                             .replace_environment = true,
                             .input = ""}));
    if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
      return absl::InternalError(
          absl::StrCat(command[0], " failed: ", run.output));
    }
    return absl::OkStatus();
  }

  std::string root_;
  std::string out_;
  std::string directory_;
  std::vector<std::pair<std::string, std::string>> environment_ = {
      {"TZ", "UTC0"}};
};

absl::Status DoSteps(std::span<char *const> arguments) {
  ASSIGN_OR_RETURN(std::string root, bedrock::syscalls::getcwd());
  Runner runner(std::move(root), arguments[0], arguments[1]);
  std::vector<std::string> rest(arguments.begin() + 2, arguments.end());
  std::span<const std::string> steps = rest;
  while (!steps.empty()) {
    auto length =
        static_cast<size_t>(std::ranges::find(steps, "--") - steps.begin());
    if (length == 0 || length == steps.size()) {
      return absl::InvalidArgumentError("a step is empty or has no end");
    }
    RETURN_IF_ERROR(runner.Do(steps.first(length)));
    steps = steps.subspan(length + 1);
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() < 2) {
    absl::FPrintF(stderr,
                  "usage: run_in_directory OUT DIRECTORY [STEP... --]...\n");
    return 2;
  }
  absl::Status status = refold::DoSteps(arguments);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "run_in_directory: %s\n", status.ToString());
  return 1;
}
