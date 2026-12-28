// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which bits the quick model of JPEG pictures makes of a number
// (refold/jpeg_quick_number.h).
//
// Claim: whoever reads the bits that were written of a number gets the number,
// for each that there can be, and was asked for them in the same contexts, all
// of which there are. Damaged bits make no number that is larger. Taken for
// granted: a bit that is written with a chance comes back with the same one
// (coder_range_proof.cc), and the chances of both come out the same, as they
// are worked out by the same lines from the same numbers.
#include <array>
#include <cstdint>
#include <cstdlib>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/jpeg_quick_number.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// The bits of one number in their order, and what each was asked with.
struct Bits {
  static constexpr uint32_t kMost = 2 + 2 * kMostJpegDigits;
  static constexpr uint32_t kDigits = 1U << 16;

  bool Code(bool bit, uint32_t context) {
    Check(at < kMost, "bits");
    if (reads) {
      Check(contexts.at(at) == context, "context");
      return written.at(at++);
    }
    contexts.at(at) = context;
    written.at(at++) = bit;
    return bit;
  }
  bool Bit(bool bit, JpegQuickNode node) {
    Check(node > JpegQuickNode::kIsEnd && node < JpegQuickNode::kEnd, "node");
    return Code(bit, digits << 8 | static_cast<uint32_t>(node));
  }
  void SetDigits(uint32_t count) { digits = count; }
  bool Digit(bool bit, uint32_t context) {
    Check(context < kJpegDigitContexts, "digit");
    return Code(bit, kDigits | context);
  }

  bool reads = false;
  uint32_t at = 0;
  uint32_t digits = 0;
  std::array<bool, kMost> written = {};
  std::array<uint32_t, kMost> contexts = {};
};

// Whatever it is asked, it says anything.
struct AnyBits {
  static bool Bit(bool /*bit*/, JpegQuickNode /*node*/) { return AnyBool(); }
  static void SetDigits(uint32_t /*count*/) {}
  static bool Digit(bool /*bit*/, uint32_t /*context*/) { return AnyBool(); }
};

void ProveNumber() {
  auto value = static_cast<int32_t>(AnyNumber());
  Assume(value >= -kMostQuickNumber && value <= kMostQuickNumber);
  bool is_negative = AnyBool();
  Bits bits;
  Check(CodeQuickNumber(value, is_negative, bits) == value, "written");
  uint32_t end = bits.at;
  bits.reads = true;
  bits.at = 0;
  bits.digits = 0;
  // A reader has no number to give.
  Check(CodeQuickNumber(0, is_negative, bits) == value, "read");
  Check(bits.at == end, "end");
}

void ProveDamage() {
  AnyBits bits;
  int32_t value = CodeQuickNumber(0, AnyBool(), bits);
  Check(std::abs(value) <= kMostQuickNumber, "limit");
}

}  // namespace
}  // namespace refold

int main() {
  if (refold::AnyBool()) {
    refold::ProveDamage();
    return 0;
  }
  refold::ProveNumber();
  refold::Reached();
  return 0;
}
