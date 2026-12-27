// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uudecode IN OUT: decodes one uuencoded file.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"

namespace refold {
namespace {

absl::StatusOr<std::string> Decode(std::string_view text) {
  std::string bytes;
  bool begun = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (!begun) {
      begun = absl::StartsWith(line, "begin ");
      continue;
    }
    if (line == "end") return bytes;
    if (line.empty()) continue;
    auto value = [&](size_t i) {
      return i < line.size() ? (static_cast<uint32_t>(line[i]) - ' ') & 0x3F
                             : 0;
    };
    size_t size = value(0);
    size_t end = bytes.size() + size;
    for (size_t i = 1; bytes.size() < end; i += 4) {
      uint32_t three = value(i) << 18 | value(i + 1) << 12 | value(i + 2) << 6 |
                       value(i + 3);
      for (int shift : {16, 8, 0}) {
        bytes.push_back(static_cast<char>(three >> shift & 0xFF));
      }
    }
    bytes.resize(end);
  }
  return absl::DataLossError("The file has no end");
}

absl::Status Main(std::span<char *const> arguments) {
  if (arguments.size() != 3) {
    return absl::InvalidArgumentError("usage: uudecode IN OUT");
  }
  ASSIGN_OR_RETURN(std::string text, bedrock::ReadFileToString(arguments[1]));
  ASSIGN_OR_RETURN(std::string bytes, Decode(text));
  return bedrock::WriteStringToFile(arguments[2], bytes);
}

}  // namespace
}  // namespace refold

int main(int argc, char *argv[]) {
  absl::Status status =
      refold::Main(bedrock::SpanOf(argv, static_cast<size_t>(argc)));
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "uudecode: %s\n", status.ToString());
  return 1;
}
