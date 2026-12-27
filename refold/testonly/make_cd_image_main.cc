// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the image of fake_cd_image.h, for the archives that hold it:
// make_cd_image FILE.

#include <cstddef>
#include <cstdio>
#include <span>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "refold/testonly/fake_cd_image.h"

int main(int argc, char **argv) {
  std::span<char *> args = bedrock::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() != 2) return 2;
  absl::Status status =
      bedrock::WriteStringToFile(args[1], refold::MakeCdImage());
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_cd_image: %s\n", status.ToString());
  return 1;
}
