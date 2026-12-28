// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/sound_values.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::Lt;

// Fails unless each value that is used comes back from its number, also after
// the values were written and read. Returns how many bytes that took.
size_t ExpectComesBack(const SoundValues::Used &used) {
  std::vector<int16_t> values;
  for (size_t i = 0; i < used.size(); ++i) {
    if (used[i]) {
      values.push_back(static_cast<int16_t>(static_cast<int32_t>(i) - 32'768));
    }
  }
  SoundValues written(used);
  std::string bytes = written.Write();
  std::vector<int16_t> numbers = values;
  written.Number(numbers);
  for (size_t i = 0; i + 1 < numbers.size(); ++i) {
    EXPECT_EQ(numbers[i] + 1, numbers[i + 1]);
  }
  std::vector<int16_t> read = numbers;
  SoundValues::Read(bytes).Restore(read);
  EXPECT_TRUE(read == values);
  return bytes.size();
}

TEST(SoundValuesTest, EveryValueComesBack) {
  std::mt19937 random(1);
  for (uint32_t of_100 : {0U, 1U, 30U, 99U, 100U}) {
    SoundValues::Used used;
    for (size_t i = 0; i < used.size(); ++i) used[i] = random() % 100 < of_100;
    ExpectComesBack(used);
  }
  SoundValues::Used used;
  used[0] = true;
  ExpectComesBack(used);
  used[65'535] = true;
  ExpectComesBack(used);
}

TEST(SoundValuesTest, ThoseOfSoundThatWasMadeLouderTakeLittle) {
  SoundValues::Used used;
  for (int32_t i = -8'000; i < 8'000; ++i) {
    used.set(SoundValues::PlaceOf(static_cast<int16_t>(i * 3.7)));
  }
  EXPECT_THAT(ExpectComesBack(used), Lt(1'500U));
  used.set();
  EXPECT_THAT(ExpectComesBack(used), Lt(100U));
}

TEST(SoundValuesTest, NumbersBeginAtZero) {
  SoundValues::Used used;
  for (int16_t value : std::to_array<int16_t>({-300, -20, 0, 7, 9})) {
    used.set(SoundValues::PlaceOf(value));
  }
  std::vector<int16_t> samples = {9, 0, -20, -300, 7};
  SoundValues(used).Number(samples);
  EXPECT_THAT(samples, ElementsAre(2, 0, -1, -2, 1));
}

// As damaged data may have it.
TEST(SoundValuesTest, NumbersThatNoneHasGiveSomeValue) {
  SoundValues::Used used;
  used.set(SoundValues::PlaceOf(-5));
  used.set(SoundValues::PlaceOf(6));
  std::vector<int16_t> samples = {-32'768, -1, 0, 32'767};
  SoundValues(used).Restore(samples);
  EXPECT_THAT(samples, ElementsAre(-5, -5, 6, 6));
  SoundValues({}).Restore(samples);
  EXPECT_THAT(samples, ElementsAre(-5, -5, 6, 6));
}

}  // namespace
}  // namespace refold
