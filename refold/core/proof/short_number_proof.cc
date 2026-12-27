// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Short numbers (refold/core/encoding.h).
//
// Claim: a number of 64 bits is read as it was written, and the reader is then
// at the byte after it, whether there is one or not. So a list of numbers of
// any length is read as it was written.
//
// Proved for every value, without induction: a number has no more than 64 bits,
// so the loops turn at most ten times.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "refold/core/encoding.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

void ProveShortNumber() {
  uint64_t number = AnyNumber();
  ShortBytes written = ShortBytesOf(number);
  Check(written.count >= 1 && written.count <= written.bytes.size(), "count");
  std::array<char, 11> file = {};
  for (size_t i = 0; i < written.bytes.size(); ++i) file[i] = written.bytes[i];
  // What follows it, if anything does.
  bool followed = AnyBool();
  file[written.count] = static_cast<char>(AnyByte());
  size_t size = written.count + (followed ? 1 : 0);
  Decoder decoder = {.left = std::string_view(file.data(), size)};
  Check(decoder.ShortNumber() == number, "short");
  Check(decoder.ok && decoder.left.size() == (followed ? 1 : 0), "short-end");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveShortNumber();
  return 0;
}
