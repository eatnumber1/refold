// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A proof was not begun, for the reason that is in fast_coder_test.cc: what is
// here is only which cells of FastCoder a bit gets, and that both ways get the
// same is an induction over all cells.
#include "refold/fast_contexts.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/fast_coder.h"

namespace refold {
namespace {

using ::testing::Lt;
using ::testing::SizeIs;

constexpr uint32_t kKinds = 5;

struct Element {
  enum class Method { kBit, kUnary, kTree } method = Method::kBit;
  uint32_t value = 0;
  // Of a number in unary the most that it may be, of one in a tree its bits.
  uint32_t most = 1;
  uint32_t kind = 0;
  uint32_t set = 0;
  std::array<uint32_t, 3> contexts = {};
};

template <class Coder>
uint32_t Code(FastContexts<Coder> &contexts, uint32_t value,
              const Element &element) {
  switch (element.method) {
    case Element::Method::kBit:
      return contexts.Bit(value != 0, element.kind, element.set,
                          element.contexts)
                 ? 1
                 : 0;
    case Element::Method::kUnary:
      return contexts.Unary(value, element.most, element.kind, element.set,
                            element.contexts);
    case Element::Method::kTree:
      return contexts.Tree(value, element.most, element.kind, element.set,
                           element.contexts);
  }
}

std::vector<uint8_t> Written(std::span<const Element> elements) {
  FastWriter writer;
  FastContexts contexts(writer, kKinds);
  for (const Element &element : elements) {
    EXPECT_EQ(Code(contexts, element.value, element), element.value);
  }
  return writer.Finish();
}

void ExpectRead(std::span<const uint8_t> bytes,
                std::span<const Element> elements) {
  FastReader reader(bytes);
  FastContexts contexts(reader, kKinds);
  for (const Element &element : elements) {
    ASSERT_EQ(Code(contexts, 0, element), element.value);
  }
}

// Of all lengths, and with any contexts.
std::vector<Element> RandomElements(std::mt19937 &random, size_t count) {
  std::vector<Element> elements(count);
  for (Element &element : elements) {
    element.kind = static_cast<uint32_t>(random() % kKinds);
    element.set = static_cast<uint32_t>(random() % 40);
    for (uint32_t &context : element.contexts) {
      context = static_cast<uint32_t>(random() % 2 == 0 ? random() % 4
                                                        : random());
    }
    switch (random() % 3) {
      case 0:
        element.value = static_cast<uint32_t>(random() % 2);
        break;
      case 1:
        element.method = Element::Method::kUnary;
        element.most = static_cast<uint32_t>(random() % 40);
        element.value = static_cast<uint32_t>(random() % (element.most + 1));
        break;
      default:
        element.method = Element::Method::kTree;
        element.most = static_cast<uint32_t>(random() % 32);
        element.value =
            static_cast<uint32_t>(random() % (1U << element.most));
        break;
    }
  }
  return elements;
}

TEST(FastContextsTest, ReadsWhatItWrote) {
  std::mt19937 random(1);
  std::vector<Element> elements = RandomElements(random, 20'000);
  ExpectRead(Written(elements), elements);
}

// One of 15 numbers, or of 60 in more than a row of cells, that a context gives
// away. By themselves they take 3.9 and 5.9 bits.
TEST(FastContextsTest, ForeseesANumberFromAContext) {
  std::mt19937 random(1);
  std::vector<Element> in_unary(20'000);
  std::vector<Element> in_trees(20'000);
  for (size_t i = 0; i < in_unary.size(); ++i) {
    auto small = static_cast<uint32_t>(random() % 15);
    in_unary[i] = {.method = Element::Method::kUnary,
                   .value = small,
                   .most = 14,
                   .contexts = {0, small, 1}};
    auto large = static_cast<uint32_t>(random() % 60);
    in_trees[i] = {.method = Element::Method::kTree,
                   .value = large,
                   .most = 6,
                   .contexts = {0, large, 1}};
  }
  // Half a bit each.
  EXPECT_THAT(Written(in_unary), SizeIs(Lt(in_unary.size() / 16)));
  EXPECT_THAT(Written(in_trees), SizeIs(Lt(in_trees.size() / 16)));
}

// Stored data depends on these. If they differ, whoever uses them needs a new
// version of a format.
TEST(FastContextsTest, WritesTheSameBytesForGood) {
  std::mt19937 random(7);
  std::vector<uint8_t> bytes = Written(RandomElements(random, 20'000));
  uint32_t sum = 0;
  for (uint8_t byte : bytes) sum = (sum ^ byte) * 0x0100'0193U;
  EXPECT_THAT(bytes, SizeIs(20'178U));
  EXPECT_EQ(sum, 2'365'394'476U);
}

}  // namespace
}  // namespace refold
