// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proofs: crux-llvm would have to follow a hash map of any size.
#include "refold/read_order.h"

#include <array>
#include <cstddef>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

namespace refold {
namespace {

TEST(ReadOrderTest, NothingReadsItself) {
  ReadOrder order;
  std::array<ReadOrder::Place, 3> places;
  auto &[a, b, c] = places;
  EXPECT_FALSE(order.Add(a, a));
  ReadOrder::Edge ab = order.Add(a, b);
  EXPECT_TRUE(ab);
  EXPECT_FALSE(order.Add(b, a));
  ReadOrder::Edge again = order.Add(a, b);
  EXPECT_TRUE(again);
  ReadOrder::Edge bc = order.Add(b, c);
  EXPECT_TRUE(bc);
  EXPECT_FALSE(order.Add(c, a));
  // One of two is still there.
  again = ReadOrder::Edge();
  EXPECT_FALSE(order.Add(c, a));
  ab = ReadOrder::Edge();
  EXPECT_TRUE(order.Add(c, a));
}

// Against a search of all that there is.
TEST(ReadOrderTest, RefusesWhatClosesACircleAndNothingElse) {
  constexpr size_t kCount = 12;
  struct Read {
    size_t reader;
    size_t read;
    ReadOrder::Edge edge;
  };
  std::mt19937 random(1);
  size_t refused = 0;
  for (int run = 0; run < 200; ++run) {
    ReadOrder order;
    std::array<ReadOrder::Place, kCount> places;
    std::vector<Read> reads;
    for (int step = 0; step < 100; ++step) {
      if (random() % 4 == 0 && !reads.empty()) {
        std::swap(reads[random() % reads.size()], reads.back());
        reads.pop_back();
        continue;
      }
      size_t reader = random() % kCount;
      size_t read = random() % kCount;
      std::array<bool, kCount> below{};
      below.at(read) = true;
      for (size_t i = 0; i < kCount; ++i) {
        for (const Read &one : reads) {
          if (below.at(one.reader)) below.at(one.read) = true;
        }
      }
      ReadOrder::Edge edge = order.Add(places.at(reader), places.at(read));
      ASSERT_EQ(static_cast<bool>(edge), !below.at(reader));
      if (!edge) {
        ++refused;
        continue;
      }
      reads.push_back(
          {.reader = reader, .read = read, .edge = std::move(edge)});
    }
  }
  EXPECT_GT(refused, 1000);
}

TEST(ReadOrderTest, ManyMayUseItAtOnce) {
  ReadOrder order;
  std::array<ReadOrder::Place, 6> places;
  std::vector<std::jthread> threads;
  for (size_t number = 0; number < places.size(); ++number) {
    threads.emplace_back([&, number] {
      for (int i = 0; i < 2000; ++i) {
        // They would close a circle if all were taken.
        ReadOrder::Edge edge = order.Add(
            places.at(number), places.at((number + 1) % places.size()));
      }
    });
  }
}

}  // namespace
}  // namespace refold
