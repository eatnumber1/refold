// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How the scans of a JPEG picture send its numbers in parts
// (refold/jpeg_part_step.h).
//
// Claim: after each scan a reader has all bits that were sent of a number, or
// refuses it if they are too large, and the length of a run comes back. By
// induction from scan to scan, for any number of 16 bits. Damage makes none too
// large. Taken for granted: the Huffman codes, the order of the bits, and that
// a scan takes these steps for the right numbers (jpeg_scans_test.cc).
#include <cstdint>
#include <cstdlib>

#include "refold/core/proof/harness.h"
#include "refold/jpeg_blocks.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/jpeg_part_step.h"
#endif
#include PROVED_HEADER

namespace refold {
namespace {

// What T.81 allows is less than this.
constexpr uint32_t kMostLow = 13;

int16_t AnyShort() { return static_cast<int16_t>(AnyNumber()); }

// The bits that were sent, in their places.
int32_t KnownFirst(int16_t value, uint32_t low) {
  return (int32_t{value} >> low) * (1 << low);
}
int32_t KnownOther(int16_t value, uint32_t low) {
  int32_t size = std::abs(int32_t{value}) >> low << low;
  return value < 0 ? -size : size;
}

void CheckKnown(bool is_taken, int32_t number, int32_t known) {
  Check(is_taken == (std::abs(known) < kJpegLimit), "refused");
  Check(!is_taken || number == known, "known");
}

void ProveSet(uint32_t low) {
  int16_t value = AnyShort();
  int16_t number = 0;
  bool is_taken = SetJpegNumber(JpegFirstPart(value, low), low, number);
  CheckKnown(is_taken, number, KnownFirst(value, low));

  auto size = static_cast<int32_t>(JpegOtherPart(value, low));
  number = 0;
  is_taken = SetJpegNumber(value < 0 ? -size : size, low, number);
  CheckKnown(is_taken, number, KnownOther(value, low));
  if (low == 0) {
    Check(KnownFirst(value, 0) == value, "all-first");
    Check(KnownOther(value, 0) == value, "all-other");
  }
}

void ProveRefineFirst(uint32_t low) {
  int16_t value = AnyShort();
  int32_t before = KnownFirst(value, low + 1);
  Assume(std::abs(before) < kJpegLimit);
  auto number = static_cast<int16_t>(before);
  uint32_t bit = static_cast<uint32_t>(JpegFirstPart(value, low)) & 1;
  bool is_taken = RefineJpegFirst(bit, low, number);
  CheckKnown(is_taken, number, KnownFirst(value, low));
}

void ProveRefineOther(uint32_t low) {
  int16_t value = AnyShort();
  int32_t before = KnownOther(value, low + 1);
  Assume(std::abs(before) < kJpegLimit);
  auto number = static_cast<int16_t>(before);
  uint32_t part = JpegOtherPart(value, low);
  // A writer sends one that was 0 as a new one, which is 1 and has a sign.
  Check((number == 0) == (part <= 1), "new");
  if (number == 0) return;
  bool is_taken = RefineJpegOther(part & 1, low, number);
  CheckKnown(is_taken, number, KnownOther(value, low));
}

// `low` need not be the one that the number was sent with before.
void ProveDamage(uint32_t low) {
  int16_t first = AnyShort();
  Assume(std::abs(int32_t{first}) < kJpegLimit);
  int16_t other = first;
  uint32_t bit = AnyBool() ? 1 : 0;
  if (RefineJpegFirst(bit, low, first)) {
    Check(std::abs(int32_t{first}) < kJpegLimit, "first-limit");
  }
  if (RefineJpegOther(bit, low, other)) {
    Check(std::abs(int32_t{other}) < kJpegLimit, "other-limit");
  }
}

void ProveRun(uint32_t bits) {
  uint32_t length =
      1U << bits | (static_cast<uint32_t>(AnyNumber()) & ((1U << bits) - 1));
  JpegRunLength run = JpegRunLengthOf(length);
  Check(run.bits == bits, "run-bits");
  Check(run.more >> bits == 0, "run-more");
  Check(JpegRunLength{.bits = bits, .more = run.more}.length() == length,
        "run");
}

}  // namespace
}  // namespace refold

// Each case ends the run, so that crux follows as many paths as there are cases
// and not every way through all of them.
int main() {
  auto low = static_cast<uint32_t>(refold::AnyNumber());
  refold::Assume(low <= refold::kMostLow);
  for (auto prove : {refold::ProveSet, refold::ProveRefineFirst,
                     refold::ProveRefineOther, refold::ProveDamage}) {
    if (!refold::AnyBool()) continue;
    prove(low);
    return 0;
  }
  for (uint32_t bits = 0; refold::kMostJpegRun >> bits != 0; ++bits) {
    if (!refold::AnyBool()) continue;
    refold::ProveRun(bits);
    return 0;
  }
  refold::Reached();
  return 0;
}
