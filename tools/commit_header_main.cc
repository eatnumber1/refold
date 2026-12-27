// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the header of commit_header.bzl:
//
//   commit_header STATUS VARIABLE OUT
//
// STATUS is what Bazel makes of the output of workspace_status.sh.
#include <fcntl.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"

namespace refold {
namespace {

absl::Status WriteHeader(std::string_view status_path,
                         std::string_view variable, std::string_view out) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor status_file,
                   bedrock::syscalls::open(status_path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string status, bedrock::ReadAll(status_file));
  std::string_view commit = "unknown";
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "STABLE_REFOLD_COMMIT ")) commit = line;
  }
  std::string header = absl::StrFormat("inline constexpr char %s[] = \"%s\";\n",
                                       variable, commit);
  std::string_view rest = header;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(size_t written,
                     bedrock::syscalls::write(file, rest.data(), rest.size()));
    rest.remove_prefix(written);
  }
  return absl::OkStatus();
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() != 3) {
    absl::FPrintF(stderr, "usage: commit_header STATUS VARIABLE OUT\n");
    return 2;
  }
  absl::Status status =
      refold::WriteHeader(arguments[0], arguments[1], arguments[2]);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "commit_header: %s\n", status.ToString());
  return 1;
}
