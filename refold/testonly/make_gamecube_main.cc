// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the image of a GameCube disc that nobody made (fake_gamecube.h):
// make_gamecube KIND FILE
// The kinds are "padded", and "wiped" and "moved" of the same disc: with zeros
// for padding, and with its files moved together.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "refold/testonly/fake_gamecube.h"

int main(int argc, char *argv[]) {
  std::span<char *const> arguments =
      bedrock::SpanOf(argv, static_cast<size_t>(argc));
  std::string_view kind = arguments.size() == 3 ? arguments[1] : "";
  refold::FakeGameCube disc = {.files = refold::MakeGameFiles(6, 200'000)};
  if (kind == "wiped") {
    disc.gaps = refold::FakeGameCube::Gaps::kWiped;
  } else if (kind == "moved") {
    disc.gaps = refold::FakeGameCube::Gaps::kMoved;
    // No multiple of a block.
    disc.size = 1'600'000;
  } else if (kind != "padded") {
    absl::FPrintF(stderr, "usage: make_gamecube padded|wiped|moved FILE\n");
    return 2;
  }
  absl::Status status = bedrock::WriteStringToFile(std::string(arguments[2]),
                                                   refold::MakeGameCube(disc));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "make_gamecube: %s\n", status.ToString());
  return 1;
}
