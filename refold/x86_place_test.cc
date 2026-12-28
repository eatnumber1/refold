// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/x86_place.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::Eq;
using ::testing::Ne;

// Where in an instruction the next byte is.
uint64_t Place(const X86Place &place) { return place.Contexts()[0]; }

TEST(X86PlaceTest, EachInstructionEndsWhereTheNextBegins) {
  // As the manual of Intel has them, for 32 bits.
  const std::vector<std::vector<uint8_t>> kInstructions = {
      {0x55},                                // push ebp
      {0x8B, 0xEC},                          // mov ebp, esp
      {0x83, 0xEC, 0x10},                    // sub esp, 16
      {0x81, 0xEC, 0x00, 0x01, 0x00, 0x00},  // sub esp, 256
      {0x66, 0x81, 0xC1, 0x34, 0x12},        // add cx, 0x1234
      {0x8B, 0x45, 0x08},                    // mov eax, [ebp+8]
      {0x8B, 0x44, 0x24, 0x04},              // mov eax, [esp+4]
      {0x8B, 0x04, 0x85, 1, 2, 3, 4},        // mov eax, [eax*4+n]
      {0x8B, 0x0D, 1, 2, 3, 4},              // mov ecx, [n]
      {0x8D, 0x84, 0x88, 1, 2, 3, 4},        // lea eax, [eax+ecx*4+n]
      {0xC7, 0x45, 0xFC, 1, 2, 3, 4},        // mov [ebp-4], n
      {0xE8, 1, 2, 3, 4},                    // call
      {0x74, 0x10},                          // jz
      {0x0F, 0x84, 1, 2, 3, 4},              // jz
      {0x0F, 0xB6, 0xC0},                    // movzx eax, al
      {0x0F, 0xAF, 0xC1},                    // imul eax, ecx
      {0xF6, 0x45, 0x08, 0x01},              // test byte [ebp+8], 1
      {0xF7, 0xC1, 1, 2, 3, 4},              // test ecx, n
      {0xF7, 0xD8},                          // neg eax
      {0xF3, 0xA5},                          // rep movsd
      {0xA1, 1, 2, 3, 4},                    // mov eax, [n]
      {0x68, 1, 2, 3, 4},                    // push n
      {0x6A, 0x01},                          // push 1
      {0x05, 1, 2, 3, 4},                    // add eax, n
      {0xB8, 1, 2, 3, 4},                    // mov eax, n
      {0xD9, 0x45, 0x08},                    // fld [ebp+8]
      {0xC8, 0x10, 0x00, 0x00},              // enter
      {0xC2, 0x08, 0x00},                    // ret 8
      {0xC3},                                // ret
  };
  X86Place place;
  const uint64_t kBegin = Place(place);
  // Twice, so that each has some other before it.
  for (int round = 0; round < 2; ++round) {
    for (const std::vector<uint8_t> &instruction : kInstructions) {
      SCOPED_TRACE(static_cast<int>(instruction.front()));
      for (size_t i = 0; i < instruction.size(); ++i) {
        if (i != 0) EXPECT_THAT(Place(place), Ne(kBegin));
        place.Add(instruction[i]);
      }
      EXPECT_THAT(Place(place), Eq(kBegin));
    }
  }
}

TEST(X86PlaceTest, TheInstructionsBeforeAreKnown) {
  X86Place one;
  X86Place other;
  one.Add(0x55);
  other.Add(0xC3);
  // Both are at the beginning of an instruction, but after another one.
  EXPECT_EQ(one.Contexts()[2], other.Contexts()[2]);
  EXPECT_NE(one.Contexts()[3], other.Contexts()[3]);
  one.Add(0x55);
  other.Add(0x55);
  EXPECT_EQ(one.Contexts()[3], other.Contexts()[3]);
  EXPECT_NE(one.Contexts()[4], other.Contexts()[4]);
}

}  // namespace
}  // namespace refold
