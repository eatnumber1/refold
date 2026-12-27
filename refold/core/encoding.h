// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The forms in which refold writes numbers and texts into its own files.
#ifndef REFOLD_CORE_ENCODING_H_
#define REFOLD_CORE_ENCODING_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace refold {

// 8 bytes, the lowest first.
void AppendNumber(std::string &out, uint64_t number);
// 7 bits in each byte, the lowest first, and in the highest bit whether another
// byte follows: a small number is short.
void AppendShortNumber(std::string &out, uint64_t number);
// Its size as a number, and then it.
void AppendText(std::string &out, std::string_view text);

// Takes parts from the front of `left`. After a part that is not all there,
// `ok` is false and the rest is empty.
struct Decoder {
  std::string_view left;
  bool ok = true;

  std::string_view Bytes(uint64_t count);
  uint64_t Number();
  // A number that has to fit 32 bits.
  uint32_t Number32();
  // What AppendShortNumber wrote.
  uint64_t ShortNumber();
  std::string_view Text();
};

}  // namespace refold

#endif  // REFOLD_CORE_ENCODING_H_
