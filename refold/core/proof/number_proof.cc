// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Numbers of 8 bytes, and places given as distances (refold/core/encoding.h).
//
// Claim: a number of 64 bits is read as it was written, and the reader is then
// at the byte after it. A place less than 2^63 from another comes back from its
// distance.
//
// Proved for every value, without induction: no loop depends on the value.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "refold/core/encoding.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

void ProveNumber() {
  uint64_t number = AnyNumber();
  NumberBytes written = BytesOfNumber(number);
  std::array<char, 9> file = {};
  for (size_t i = 0; i < written.size(); ++i) file[i] = written[i];
  file[8] = static_cast<char>(AnyByte());
  Decoder decoder = {.left = std::string_view(file.data(), file.size())};
  Check(decoder.Number() == number, "number");
  Check(decoder.ok && decoder.left.size() == 1, "number-end");
}

void ProvePlace() {
  uint64_t from = AnyNumber();
  uint64_t place = AnyNumber();
  constexpr uint64_t kApart = uint64_t{1} << 63;
  Assume(place >= from ? place - from < kApart : from - place < kApart);
  Check(PlaceAt(from, DistanceOf(from, place)) == place, "place");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::ProveNumber();
  refold::ProvePlace();
  return 0;
}
