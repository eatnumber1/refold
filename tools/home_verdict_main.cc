// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Test helper for run_in_directory_test: exits 0 only if HOME is set and
// empty, and prints it to stderr otherwise.
// include-cleaner does not attribute stderr to <cstdio>.
// NOLINTNEXTLINE(misc-include-cleaner): stderr is declared in <cstdio>.
#include <cstdio>
#include <optional>
#include <string>

#include "absl/strings/str_format.h"
#include "bedrock/syscalls_environment.h"

int main() {
  std::optional<std::string> home = bedrock::syscalls::getenv("HOME");
  if (!home.has_value()) {
    absl::FPrintF(stderr, "HOME is not set\n");
    return 2;
  }
  if (home->empty()) return 0;
  absl::FPrintF(stderr, "%s\n", *home);
  return 1;
}
