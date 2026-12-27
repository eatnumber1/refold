// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the C++ types that object files define (type_names.bzl):
//
//   type_names OUT DWARFDUMP OBJECT...
#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <cstdio>
#include <set>
#include <span>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "tools/output_file.h"
#include "tools/type_names.h"

namespace refold {
namespace {

absl::Status WriteTypes(const std::string &out, const std::string &dwarfdump,
                        std::span<char *const> objects) {
  std::set<DefinedType> types;
  for (const char *object : objects) {
    const std::array<std::string, 3> kCommand = {dwarfdump, "--debug-info",
                                                 object};
    ASSIGN_OR_RETURN(
        bedrock::ProgramRun run,
        bedrock::RunProgram(dwarfdump, kCommand, bedrock::Capture::kStdout));
    if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
      return absl::InternalError(absl::StrCat("cannot dump ", object));
    }
    // Of a file that defines nothing, clang writes no debug information.
    types.merge(TypesOf(run.output));
  }
  return WriteOutputFile(out, FormatTypes(types));
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  if (arguments.size() < 2) {
    absl::FPrintF(stderr, "usage: type_names OUT DWARFDUMP OBJECT...\n");
    return 2;
  }
  absl::Status status =
      refold::WriteTypes(arguments[0], arguments[1], arguments.subspan(2));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "type_names: %s\n", status.ToString());
  return 1;
}
