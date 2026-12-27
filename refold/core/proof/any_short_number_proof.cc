// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Reading a short number from bytes that may be damaged (Decoder,
// refold/core/encoding.h).
//
// Claim: of any bytes, the reader stays inside them, and takes a number if and
// only if one is there: a byte that is the last of a number, among the first
// ten, and no more than 64 bits.
//
// Proved for up to eleven bytes, without induction: it looks at no more than
// ten.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "refold/core/encoding.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

// How many bytes the number at the front has. 0 if there is none.
size_t NumberAt(const std::array<char, 11> &file, uint64_t size) {
  constexpr size_t kMost = 10;
  for (size_t i = 0; i < kMost; ++i) {
    if (i >= size) return 0;
    auto byte = static_cast<uint8_t>(file[i]);
    if (byte < 0x80) {
      // Nine bytes have 63 bits.
      return i + 1 < kMost || byte <= 1 ? i + 1 : 0;
    }
  }
  return 0;
}

void ProveAnyBytes() {
  std::array<char, 11> file = {};
  for (char &byte : file) byte = static_cast<char>(AnyByte());
  uint64_t size = AnyNumber();
  Assume(size <= file.size());
  Decoder decoder = {.left = std::string_view(file.data(), size)};
  decoder.ShortNumber();
  size_t number = NumberAt(file, size);
  Check(decoder.ok == (number != 0), "refused");
  Check(decoder.left.size() == (number != 0 ? size - number : 0), "end");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveAnyBytes();
  return 0;
}
