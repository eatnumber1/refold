// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The forms in which refold writes numbers and texts into its own files.
#ifndef REFOLD_CORE_ENCODING_H_
#define REFOLD_CORE_ENCODING_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace refold {

// A number as 8 bytes, the lowest first.
using NumberBytes = std::array<char, 8>;
NumberBytes BytesOfNumber(uint64_t number);

// A number as the first `count` of these, with 7 bits in each byte, the lowest
// first, and in the highest bit whether another byte follows: a small number is
// short.
struct ShortBytes {
  std::array<char, 10> bytes = {};
  size_t count = 0;
};
ShortBytes ShortBytesOf(uint64_t number);

// How `place` is written as one number that is the smaller the nearer it is to
// `from`, and back. They are less than 2^63 apart, as any two in a file are.
uint64_t DistanceOf(uint64_t from, uint64_t place);
uint64_t PlaceAt(uint64_t from, uint64_t distance);

// BytesOfNumber.
void AppendNumber(std::string &out, uint64_t number);
// ShortBytesOf.
void AppendShortNumber(std::string &out, uint64_t number);
// DistanceOf, as a short number.
void AppendDistance(std::string &out, uint64_t from, uint64_t place);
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
  // What AppendDistance wrote with the same `from`. One that lies before 0 is
  // far beyond any place that there is.
  uint64_t Place(uint64_t from);
  std::string_view Text();
};

}  // namespace refold

#endif  // REFOLD_CORE_ENCODING_H_
