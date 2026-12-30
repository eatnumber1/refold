// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test whose rule has the verdict already (verdict.bzl): `<test>.failure`
// beside the executable says what is wrong, and is empty if the test passes.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (arguments.empty()) {
    absl::FPrintF(stderr,
                  "missing executable path: run this with bazel test\n");
    return 2;
  }
  absl::StatusOr<std::string> failure =
      bedrock::ReadFileToString(absl::StrCat(arguments[0], ".failure"));
  if (!failure.ok()) {
    absl::FPrintF(stderr, "could not read verdict file: %s\n",
                  failure.status().ToString());
    return 2;
  }
  if (failure->empty()) return 0;
  absl::FPrintF(stderr, "%s\n", *failure);
  return 1;
}
