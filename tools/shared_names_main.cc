// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The test of type_names.bzl: fails if two types of the lists have one name.
//
//   shared_names LIST...
#include <cstddef>
#include <cstdio>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "tools/type_names.h"

int main(int argc, char *argv[]) {
  std::set<refold::DefinedType> types;
  for (const char *list :
       bedrock::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    absl::StatusOr<std::string> lines = bedrock::ReadFileToString(list);
    if (!lines.ok() || !refold::ParseTypes(*lines, types)) {
      absl::FPrintF(stderr, "%s is no list of types\n", list);
      return 1;
    }
  }
  std::vector<std::string> found = refold::SharedNames(types);
  for (const std::string &line : found) absl::PrintF("%s\n", line);
  if (types.empty()) absl::PrintF("no type was found at all\n");
  if (!found.empty()) {
    absl::PrintF(
        "The linker takes the code of one for the other: rename one, or put it "
        "in an unnamed namespace.\n");
  }
  return found.empty() && !types.empty() ? 0 : 1;
}
