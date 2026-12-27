// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs RARLAB's rar so that the same files give the same archive each time:
// make_rar RAR DIRECTORY SWITCH... -- FILE...
// The archive in DIRECTORY is NAME.rar, or its volumes, where NAME is that of
// the directory. In it, the files are in the order that they are given, by
// their names without a path, and all of one time.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

namespace fs = std::filesystem;

// 2020-01-02 03:04:06 UTC. RAR stores even seconds best.
constexpr std::time_t kTime = 1'577'934'246;

absl::Status MakeRar(std::span<const std::string_view> args) {
  auto separator = absl::c_find(args, "--");
  auto middle = static_cast<size_t>(separator - args.begin());
  if (middle < 2 || separator == args.end()) {
    return absl::InvalidArgumentError(
        "not a program, a directory, switches, -- and files");
  }
  std::error_code error;
  fs::path rar = fs::absolute(args[0], error);
  fs::path out = fs::absolute(args[1], error);
  // The files are copied to it, because in the sandbox each is a link.
  fs::path work = out;
  work += ".work";
  if (error || !fs::create_directories(work, error)) {
    return absl::InternalError(
        absl::StrCat("cannot make ", work.string(), ": ", error.message()));
  }

  std::vector<std::string> command = {
      "rar", "a",
      // Neither a file of settings, nor messages but errors.
      "-cfg-", "-inul", "-ds"};
  for (std::string_view one : args.subspan(2, middle - 2)) {
    command.emplace_back(one);
  }
  command.push_back((out / (out.filename().string() + ".rar")).string());
  for (std::string_view file : args.subspan(middle + 1)) {
    std::string name = fs::path(file).filename().string();
    std::string copy = (work / name).string();
    ASSIGN_OR_RETURN(std::string bytes, bedrock::ReadFileToString(file));
    RETURN_IF_ERROR(bedrock::WriteStringToFile(copy, bytes));
    std::array<std::timespec, 2> times = {
        {{.tv_sec = kTime, .tv_nsec = 0}, {.tv_sec = kTime, .tv_nsec = 0}}};
    if (chmod(copy.c_str(), 0644) != 0 ||
        utimensat(AT_FDCWD, copy.c_str(), times.data(), 0) != 0) {
      return absl::ErrnoToStatus(errno, copy);
    }
    command.push_back(name);
  }

  std::string directory = work.string();
  const std::vector<std::pair<std::string, std::string>> environment = {
      {"TZ", "UTC"}};
  ASSIGN_OR_RETURN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(rar.string(), command, bedrock::Capture::kOutput,
                          {.directory = directory,
                           .environment = environment,
                           .replace_environment = true}));
  fs::remove_all(work, error);
  if (run.wait_status != 0) {
    return absl::InternalError(
        absl::StrCat("rar ended with ", run.wait_status, ": ", run.output));
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char **argv) {
  std::vector<std::string_view> args;
  for (char *arg :
       bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    args.emplace_back(arg);
  }
  absl::Status status = refold::MakeRar(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_rar: %s\n", status.ToString());
  return 1;
}
