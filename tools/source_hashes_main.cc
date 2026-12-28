// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the file of source_hashes.bzl:
//
//   source_hashes OUT LINES
//
// LINES is a file with what HashSources reads.
#include <fcntl.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/output_file.h"
#include "tools/source_hashes.h"

namespace refold {
namespace {

absl::StatusOr<std::string> Contents(const std::string &path) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::open(path, O_RDONLY));
  return bedrock::ReadAll(file);
}

absl::Status WriteHashes(const std::string &out, const std::string &path) {
  ASSIGN_OR_RETURN(std::string lines, Contents(path));
  ASSIGN_OR_RETURN(SourceHashes hashes, HashSources(lines, Contents));
  return WriteOutputFile(out, FormatHashes(hashes));
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() != 2) {
    absl::FPrintF(stderr, "usage: source_hashes OUT LINES\n");
    return 2;
  }
  absl::Status status = refold::WriteHashes(arguments[0], arguments[1]);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "source_hashes: %s\n", status.ToString());
  return 1;
}
