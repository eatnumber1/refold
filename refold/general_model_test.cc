// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_model.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/general_history.h"

namespace refold {
namespace {

using ::testing::Gt;
using ::testing::Lt;

GeneralModel::Options Orders(size_t count) {
  GeneralModel::Options options;
  for (size_t i = 0; i < count; ++i) {
    options.contexts.push_back({.last = static_cast<uint8_t>(i % 9)});
  }
  options.table_bits = GeneralModel::kFewestTableBits;
  return options;
}

// Learns the bytes, and returns how likely each bit was said to be.
std::vector<uint16_t> Learn(GeneralModel &model, std::string_view bytes) {
  std::vector<uint16_t> chances;
  for (char byte : bytes) {
    for (int i = 7; i >= 0; --i) {
      bool bit = (static_cast<uint8_t>(byte) >> i & 1) != 0;
      uint32_t chance = model.Foresee();
      chances.push_back(
          static_cast<uint16_t>(bit ? chance : (1U << 16) - chance));
      model.Learn(bit);
    }
  }
  return chances;
}

std::string Noise(size_t size) {
  std::mt19937 random(1);
  std::string noise;
  while (noise.size() < size) noise += static_cast<char>(random() & 0xFF);
  return noise;
}

TEST(GeneralModelTest, ItGetsSureOfWhatRepeats) {
  GeneralModel model(Orders(4));
  std::string text;
  for (int i = 0; i < 100; ++i) text += "over and ";
  std::vector<uint16_t> chances = Learn(model, text);
  // It knows nothing of the first bit.
  EXPECT_THAT(chances.front(), Gt(30'000));
  EXPECT_THAT(chances.front(), Lt(36'000));
  for (size_t i = chances.size() - 72; i < chances.size(); ++i) {
    EXPECT_THAT(chances[i], Gt(65'000)) << i;
  }
}

// Whoever reads makes the same model as who wrote.
TEST(GeneralModelTest, TwoModelsSayTheSame) {
  GeneralModel one(Orders(9));
  GeneralModel other(Orders(9));
  const std::string kBytes = Noise(1'000) + std::string(1'000, 'a');
  EXPECT_EQ(Learn(one, kBytes), Learn(other, kBytes));
  std::vector<uint8_t> bytes = one.Take();
  EXPECT_EQ(std::string(bytes.begin(), bytes.end()), kBytes);
}

// Limits are kept, whoever asks for more.
TEST(GeneralModelTest, TooManyContextsAreLeftOut) {
  GeneralModel most(Orders(GeneralModel::kMostContexts));
  GeneralModel::Options options = Orders(GeneralModel::kMostContexts + 5);
  options.table_bits = 1;
  GeneralModel more(options);
  const std::string kBytes = Noise(300);
  EXPECT_EQ(Learn(most, kBytes), Learn(more, kBytes));
}

// So that a coder can write either bit.
TEST(GeneralModelTest, NoBitIsEverImpossible) {
  GeneralModel model(Orders(3));
  Learn(model, std::string(20'000, '\0'));
  EXPECT_THAT(model.Foresee(), Gt(0));
  model.Learn(true);
  GeneralModel ones(Orders(3));
  for (uint16_t chance : Learn(ones, std::string(20'000, '\xFF'))) {
    ASSERT_THAT(chance, Gt(0));
  }
  EXPECT_THAT((1U << 16) - ones.Foresee(), Gt(0U));
}

}  // namespace
}  // namespace refold
