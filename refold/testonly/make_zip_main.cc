// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a program that makes zips, for zips.bzl: without a shell, and with an
// environment that is the same on every machine.
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include <array>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

struct Request {
  std::string_view program;
  std::string zip;
  // An empty directory for the members.
  std::string directory;
  std::vector<std::string> tools;
  std::vector<std::string> switches;
  std::vector<std::string> members;
};

// The arguments up to the next "--", which is taken too.
std::vector<std::string> TakeList(std::span<char *const> &arguments) {
  std::vector<std::string> list;
  while (!arguments.empty()) {
    std::string argument = arguments.front();
    arguments = arguments.subspan(1);
    if (argument == "--") break;
    list.push_back(std::move(argument));
  }
  return list;
}

absl::Status Run(const std::string &tool, std::vector<std::string> arguments,
                 std::string_view directory) {
  arguments.insert(arguments.begin(), tool);
  const std::vector<std::pair<std::string, std::string>> environment = {
      {"TZ", "UTC0"}};
  ASSIGN_OR_RETURN(
      bedrock::ProgramRun run,
      bedrock::RunProgram(tool, arguments, bedrock::Capture::kOutput,
                          {.directory = directory,
                           .environment = environment,
                           .replace_environment = true,
                           .input = ""}));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return absl::InternalError(absl::StrCat(tool, " failed: ", run.output));
  }
  return absl::OkStatus();
}

absl::Status CopyMember(const std::string &from, const std::string &to) {
  ASSIGN_OR_RETURN(std::string contents, bedrock::ReadFileToString(from));
  RETURN_IF_ERROR(bedrock::WriteStringToFile(to, contents));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(bedrock::DirFd::kCwd, to,
                                             O_RDONLY | O_CLOEXEC));
  RETURN_IF_ERROR(bedrock::syscalls::fchmod(file, 0644));
  // 2001-02-03 04:05:06 UTC.
  constexpr timespec kTime = {.tv_sec = 981173106, .tv_nsec = 0};
  return bedrock::syscalls::futimens(file, std::array{kTime, kTime}.data());
}

absl::Status MakeZip(const Request &request) {
  std::vector<std::string> names;
  for (const std::string &member : request.members) {
    std::string name = member.substr(member.rfind('/') + 1);
    RETURN_IF_ERROR(
        CopyMember(member, absl::StrCat(request.directory, "/", name)));
    names.push_back(std::move(name));
  }
  std::vector<std::string> arguments;
  if (request.program == "7zip") {
    // More threads could split the streams in another way on another machine.
    arguments = {"a", "-tzip", "-bso0", "-bsp0", "-mmt=1"};
  } else {
    arguments = {"-q"};
  }
  arguments.insert(arguments.end(), request.switches.begin(),
                   request.switches.end());
  arguments.push_back(request.zip);
  arguments.insert(arguments.end(), names.begin(), names.end());
  RETURN_IF_ERROR(Run(request.tools[0], arguments, request.directory));
  if (request.program != "torrentzip") return absl::OkStatus();

  // It only rewrites a zip that there is already. -l and -e keep it from
  // writing logs.
  RETURN_IF_ERROR(Run(request.tools[1], {"-q", "-l", "-e", request.zip},
                      request.directory));
  // It exits with 0 whatever happened.
  ASSIGN_OR_RETURN(std::string made, bedrock::ReadFileToString(request.zip));
  if (!absl::StrContains(made, "TORRENTZIPPED-")) {
    return absl::InternalError("trrntzip did not rewrite the zip");
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() < 3) {
    absl::FPrintF(stderr,
                  "usage: make_zip PROGRAM ZIP DIRECTORY TOOL... -- "
                  "SWITCH... -- MEMBER...\n");
    return 2;
  }
  // The programs run in the directory of the members.
  absl::StatusOr<std::string> root = bedrock::syscalls::getcwd();
  if (!root.ok()) return 1;
  refold::Request request = {.program = arguments[0],
                             .zip = absl::StrCat(*root, "/", arguments[1]),
                             .directory = arguments[2],
                             .tools = {},
                             .switches = {},
                             .members = {}};
  arguments = arguments.subspan(3);
  request.tools = refold::TakeList(arguments);
  for (std::string &tool : request.tools) tool = absl::StrCat(*root, "/", tool);
  request.switches = refold::TakeList(arguments);
  request.members = refold::TakeList(arguments);
  absl::Status status = refold::MakeZip(request);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_zip: %s\n", status.ToString());
  return 1;
}
