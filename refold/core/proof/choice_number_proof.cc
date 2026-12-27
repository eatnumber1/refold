// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bits that a number is written as (refold/choice_number.h).
//
// Claim: every number of 32 bits, and every one of up to 32 plain bits, comes
// back from its bits, and the reader asks for each bit as the writer gave it:
// with the same kind and contexts. So what it learns from them is the same, and
// it takes no bit too many or too few.
//
// Taken for granted: a coder gives back the bits it was given, as long as it is
// asked in the same way. For the range of a ChoiceCoder that is proven in
// coder_range_proof.cc. That a ChoiceCoder has learned the same, its code says:
// it learns from the bit that it returns and what it was asked.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/choice_number.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// Keeps what it is given, and gives it back.
class Tape {
 public:
  void Rewind() {
    end_ = next_;
    next_ = 0;
    reads_ = true;
  }
  bool at_end() const { return next_ == end_; }

  bool Bit(bool bit, uint32_t kind, std::span<const uint32_t> contexts) {
    return Take({.bit = bit,
                 .kind = kind,
                 .size = contexts.size(),
                 .first = contexts[0],
                 .second = contexts.size() > 1 ? contexts[1] : 0});
  }
  bool PlainBit(bool bit) { return Take({.bit = bit}); }

 private:
  struct Asked {
    bool bit = false;
    uint32_t kind = 0;
    size_t size = 0;
    uint32_t first = 0;
    uint32_t second = 0;
  };

  bool Take(const Asked &asked) {
    Check(next_ < asked_.size(), "bits");
    if (!reads_) {
      asked_[next_++] = asked;
      return asked.bit;
    }
    const Asked &given = asked_[next_++];
    Check(given.kind == asked.kind && given.size == asked.size &&
              given.first == asked.first && given.second == asked.second,
          "asked-the-same");
    return given.bit;
  }

  std::array<Asked, 65> asked_ = {};
  size_t next_ = 0;
  size_t end_ = 0;
  bool reads_ = false;
};

// The numbers that have `bits` bits below the highest one of the number after
// them, so that crux knows how long the loops are. All together are every one.
void ProveNumber(uint32_t bits) {
  uint64_t highest = uint64_t{1} << bits;
  // Of 32 there is only the largest.
  uint64_t rest = bits == 32 ? 0 : AnyNumber() & (highest - 1);
  auto value = static_cast<uint32_t>((highest | rest) - 1);
  auto kind = static_cast<uint32_t>(AnyNumber());
  auto context = static_cast<uint32_t>(AnyNumber());
  Tape tape;
  Check(CodeNumber(tape, value, kind, context) == value, "written");
  tape.Rewind();
  // The reader does not know it.
  auto unknown = static_cast<uint32_t>(AnyNumber());
  Check(CodeNumber(tape, unknown, kind, context) == value, "number");
  Check(tape.at_end(), "end");
}

void ProveBits() {
  auto value = static_cast<uint32_t>(AnyNumber());
  for (uint32_t count = 0; count <= 32; ++count) {
    uint32_t lowest = count == 32 ? value : value & ((1U << count) - 1);
    Tape tape;
    Check(CodeBits(tape, value, count) == lowest, "written-bits");
    tape.Rewind();
    Check(CodeBits(tape, static_cast<uint32_t>(AnyNumber()), count) == lowest,
          "plain-bits");
    Check(tape.at_end(), "end-of-bits");
  }
}

}  // namespace
}  // namespace refold

int main() {
  for (uint32_t bits = 0; bits <= 32; ++bits) refold::ProveNumber(bits);
  refold::ProveBits();
  refold::Reached();
  return 0;
}
