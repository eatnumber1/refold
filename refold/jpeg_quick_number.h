// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which bits JpegQuickModel makes of a number (refold/jpeg_quick_model.h).
// refold/core/proof/jpeg_quick_number_proof.cc proves that each comes back.
#ifndef REFOLD_JPEG_QUICK_NUMBER_H_
#define REFOLD_JPEG_QUICK_NUMBER_H_

#include <cstdint>
#include <cstdlib>

namespace refold {

// Of a number that is not 0, the most digits after its highest.
inline constexpr uint32_t kMostJpegDigits = 12;
inline constexpr int32_t kMostQuickNumber = (2 << kMostJpegDigits) - 1;

// What a bit says. Those that say something of the size are there twice, as
// numbers whose sign was foreseen are larger.
enum class JpegQuickNode : uint32_t {
  // Whether all numbers from here on are 0.
  kIsEnd = 0,
  kIsZero = 1,
  kIsForeseenSign = 2,
  kIsLonger = 3,
  kIsLongerOther = kIsLonger + kMostJpegDigits,
  kEnd = kIsLongerOther + kMostJpegDigits,
  // The highest digit after the first, which is 1. It is asked for in other
  // contexts than those above.
  kDigit = kIsZero,
  kDigitOther = kDigit + 16,
};

// Less than this is the context of a further digit.
inline constexpr uint32_t kJpegDigitContexts = 13 << 8;

// Codes a number of at most kMostQuickNumber, or less than 0 as large. It is
// foreseen to be `is_negative`. `bits` codes each bit, and returns the one that
// was written:
//   bool Bit(bool bit, JpegQuickNode node);
//   // `count` digits follow the highest: all after this is in other contexts.
//   void SetDigits(uint32_t count);
//   bool Digit(bool bit, uint32_t context);
template <class Bits>
int32_t CodeQuickNumber(int32_t value, bool is_negative, Bits &bits) {
  if (bits.Bit(value == 0, JpegQuickNode::kIsZero)) return 0;
  bool is_foreseen =
      bits.Bit((value < 0) == is_negative, JpegQuickNode::kIsForeseenSign);
  auto size = static_cast<uint32_t>(std::abs(value));
  auto longer = static_cast<uint32_t>(
      is_foreseen ? JpegQuickNode::kIsLonger : JpegQuickNode::kIsLongerOther);
  uint32_t count = 0;
  while (count < kMostJpegDigits &&
         bits.Bit(size >> (count + 1) != 0,
                  static_cast<JpegQuickNode>(longer + count))) {
    ++count;
  }
  uint32_t result = 1;
  if (count != 0) {
    bits.SetDigits(count);
    auto digit = [&](uint32_t i) { return (size >> i & 1) != 0; };
    bool first =
        bits.Bit(digit(count - 1), is_foreseen ? JpegQuickNode::kDigit
                                               : JpegQuickNode::kDigitOther);
    result = result * 2 + (first ? 1 : 0);
    for (uint32_t i = count - 1; i-- > 0;) {
      // The second one also hangs on the first.
      uint32_t before = i == count - 2 ? result & 1 : 2;
      bool next = bits.Digit(digit(i), count << 8 | i << 4 | before);
      result = result * 2 + (next ? 1 : 0);
    }
  }
  auto number = static_cast<int32_t>(result);
  return is_foreseen == is_negative ? -number : number;
}

}  // namespace refold

#endif  // REFOLD_JPEG_QUICK_NUMBER_H_
