// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Taking bytes, or a number of 8 bytes, from the front of what may be damaged
// (Decoder, refold/core/encoding.h).
//
// Claim: whatever count is asked for, the reader gives that many bytes, the
// first ones, and is then behind them; if there are fewer, it gives none, says
// so and has nothing left. A text is a number and then so many bytes, so both
// hold of it.
//
// Proved for up to eleven bytes and every count, without induction: no loop
// depends on the size.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "refold/core/encoding.h"
#include "refold/core/proof/harness.h"

namespace refold {
namespace {

void ProveBytes(std::string_view file) {
  uint64_t count = AnyNumber();
  Decoder decoder = {.left = file};
  std::string_view bytes = decoder.Bytes(count);
  bool is_there = count <= file.size();
  Check(decoder.ok == is_there, "bytes-refused");
  Check(bytes.size() == (is_there ? count : 0), "bytes-size");
  Check(decoder.left.size() == (is_there ? file.size() - count : 0),
        "bytes-end");
  if (is_there) {
    Check(bytes.data() == file.data(), "bytes-first");
    Check(decoder.left.data() == file.substr(count).data(), "bytes-behind");
  }
}

void ProveNumberOf(std::string_view file) {
  Decoder decoder = {.left = file};
  uint64_t number = decoder.Number();
  bool is_there = file.size() >= sizeof(number);
  Check(decoder.ok == is_there, "number-refused");
  Check(is_there || number == 0, "number-none");
}

}  // namespace
}  // namespace refold

int main() {
  std::array<char, 11> file = {};
  for (char &byte : file) byte = static_cast<char>(refold::AnyByte());
  uint64_t size = refold::AnyNumber();
  refold::Assume(size <= file.size());
  refold::ProveBytes({file.data(), size});
  refold::ProveNumberOf({file.data(), size});
  refold::Reached();
  return 0;
}
