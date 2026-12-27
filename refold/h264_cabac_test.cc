// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/h264_cabac.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;

// Reads `data` with steps of kinds that `seed` chooses, up to the end of the
// codeword, and writes the decisions again. The bits after the codeword are
// taken from `data`, which has to be read to within them. Empty if the codeword
// does not end in `data` with a stop bit.
struct Again {
  std::vector<uint8_t> read;
  std::vector<uint8_t> written;
};
Again ReadAndWrite(const std::vector<uint8_t> &data, unsigned seed) {
  std::mt19937 kinds(seed);
  std::array<CabacContext, 8> reads;
  for (CabacContext &context : reads) {
    context = static_cast<CabacContext>(kinds() % kCabacContexts);
  }
  std::array<CabacContext, 8> writes = reads;
  Again again;
  CabacReader reader(data);
  CabacWriter writer(again.written);
  while (reader.position() <= data.size() * 8) {
    unsigned kind = kinds() % 32;
    if (kind == 0) {
      bool end = reader.Terminate();
      writer.Terminate(end);
      if (!end) continue;
      size_t bits = reader.position();
      if (bits > data.size() * 8) break;
      size_t bytes = (bits + 7) / 8;
      unsigned padding = static_cast<unsigned>(bytes * 8 - bits);
      if ((data[bytes - 1] >> padding & 1) == 0) break;
      again.read.assign(data.begin(),
                        data.begin() + static_cast<ptrdiff_t>(bytes));
      again.read.back() =
          static_cast<uint8_t>(again.read.back() >> padding << padding);
      return again;
    }
    if (kind < 8) {
      writer.Bypass(reader.Bypass());
      continue;
    }
    size_t context = kind % reads.size();
    writer.Decision(writes[context], reader.Decision(reads[context]));
    EXPECT_THAT(writes[context], Eq(reads[context]));
  }
  return {};
}

TEST(H264CabacTest, WritesWhatItRead) {
  std::mt19937 random(1);
  size_t ended = 0;
  size_t longest = 0;
  for (unsigned seed = 0; seed < 20000; ++seed) {
    std::vector<uint8_t> data(600);
    std::ranges::generate(data, [&] { return static_cast<uint8_t>(random()); });
    data[0] &= 0x7F;
    Again again = ReadAndWrite(data, seed);
    ASSERT_THAT(again.written, Eq(again.read)) << seed;
    if (!again.read.empty()) ++ended;
    longest = std::max(longest, again.read.size());
  }
  EXPECT_GT(ended, 5000U);
  EXPECT_GT(longest, 200U);
}

// A carry goes through each of these bytes, or waits until the end.
TEST(H264CabacTest, WritesLongRunsOfOnesAndZeros) {
  size_t ended = 0;
  for (uint8_t fill : {uint8_t{0}, uint8_t{0xFF}}) {
    for (unsigned seed = 0; seed < 5000; ++seed) {
      std::mt19937 random(seed);
      std::vector<uint8_t> data(200, fill);
      for (size_t i = 0; i < 4; ++i) {
        data[i] = static_cast<uint8_t>(random());
        data[data.size() - 1 - i * 8] = static_cast<uint8_t>(random());
      }
      data[0] &= 0x7F;
      Again again = ReadAndWrite(data, seed);
      ASSERT_THAT(again.written, Eq(again.read)) << seed;
      if (!again.read.empty()) ++ended;
    }
  }
  EXPECT_GT(ended, 1000U);
}

// By hand from the standard: the range is 510, so the end lies at 508, and
// the 9 bits of 508 | 1 are 1 1111 1101.
TEST(H264CabacTest, EndsAtOnce) {
  std::vector<uint8_t> out;
  CabacWriter writer(out);
  writer.Terminate(true);
  EXPECT_THAT(out, ElementsAre(0xFE, 0x80));

  CabacReader reader(out);
  EXPECT_TRUE(reader.Terminate());
  EXPECT_THAT(reader.position(), Eq(9U));
}

// The standard allows no stream whose first 9 bits are 510 or 511. It is read
// without harm, and comes out as another.
TEST(H264CabacTest, ReadsAStartThatIsNotAllowed) {
  const std::vector<uint8_t> data(100, 0xFF);
  Again again = ReadAndWrite(data, 3);
  EXPECT_THAT(again.written == data, Eq(false));
}

TEST(H264CabacTest, SaysThatTheDataEndedTooEarly) {
  const std::vector<uint8_t> data = {1, 2};
  CabacReader reader(data);
  for (int i = 0; i < 100; ++i) reader.Bypass();
  EXPECT_THAT(reader.position(), Eq(109U));
}

}  // namespace
}  // namespace refold
