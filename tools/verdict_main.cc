// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A test whose rule has the verdict already (verdict.bzl): FAILURE says what is
// wrong, and is empty if the test passes.
#include <cstdio>
#include <cstdlib>

#include "absl/strings/str_format.h"

int main() {
  const char *failure = std::getenv("FAILURE");
  if (failure == nullptr) {
    absl::FPrintF(stderr, "FAILURE is not set: run this with bazel test\n");
    return 2;
  }
  if (*failure == '\0') return 0;
  absl::FPrintF(stderr, "%s\n", failure);
  return 1;
}
