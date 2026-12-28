// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_functions.h"

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/chd_writer.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/subchannel_codec.h"
#include "refold/testonly/file_bytes.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

constexpr size_t kSectors = 100;

std::string Noise(size_t size) {
  std::mt19937 random(5);
  std::string noise(size, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

absl::StatusOr<bedrock::FileDescriptor> EmptyFile() {
  return bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                   O_TMPFILE | O_RDWR, 0600);
}

absl::StatusOr<std::string> ChdOf(const std::string &image) {
  MemoryBytes bytes(image);
  BytesSource source(bytes);
  const std::vector<ChdTrack> kTracks = {{.type = CdSheet::TrackType::kAudio,
                                          .sector_bytes = 2352,
                                          .sectors = kSectors}};
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(
      WriteChd(kTracks, source, /*subchannel=*/nullptr, out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> chd, BytesOf(out));
  return ReadAll(*chd);
}

absl::StatusOr<std::string> SubchannelOf(const std::string &original) {
  MemoryBytes bytes(original);
  BytesSource source(bytes);
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out, EmptyFile());
  RETURN_IF_ERROR(WriteSubchannel(source, original.size(), out).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed, BytesOf(out));
  return ReadAll(*packed);
}

TEST(ChdImageFunctionTest, GivesAStretchOfTheImage) {
  std::string image = Noise(kSectors * 2352);
  ASSERT_OK_AND_ASSIGN(std::string chd, ChdOf(image));
  std::unique_ptr<const Function> function = ChdImageFunction();
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> piece,
                       OpenOwning(*function, ChdImageParameters(1000, 60'000),
                                  Own(InMemory(chd))));
  EXPECT_EQ(piece->size(), 60'000);
  EXPECT_THAT(ReadAll(*piece), IsOkAndHolds(image.substr(1000, 60'000)));
  EXPECT_THAT(ReadText(*piece, 59'990, 10),
              IsOkAndHolds(image.substr(60'990, 10)));
  // The image goes on, but the piece does not.
  EXPECT_THAT(ReadText(*piece, 59'990, 11),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// Recipes are stored, so what they are made of never changes.
TEST(ChdImageFunctionTest, ItsRecipesStayTheSame) {
  EXPECT_EQ(ChdImageFunction()->name(), "chd-image");
  EXPECT_EQ(ChdImageFunction()->version(), 1);
  EXPECT_EQ(ChdImageParameters(0x0102, 0x0A0B0C0D0E0F1011),
            std::string("\x02\x01\0\0\0\0\0\0"
                        "\x11\x10\x0F\x0E\x0D\x0C\x0B\x0A",
                        16));
  EXPECT_EQ(SubchannelFunction()->name(), "subchannel");
  EXPECT_EQ(SubchannelFunction()->version(), 1);
}

// Reads `bytes` in several threads at once, each at places of its own.
void ExpectThreadsRead(const Bytes &bytes, const std::string &expected) {
  constexpr size_t kSize = 5000;
  std::vector<std::thread> threads;
  for (uint32_t seed = 0; seed < 4; ++seed) {
    threads.emplace_back([&, seed] {
      std::mt19937 random(seed);
      for (int i = 0; i < 50; ++i) {
        size_t offset = random() % (expected.size() - kSize);
        absl::StatusOr<std::string> read = ReadText(bytes, offset, kSize);
        EXPECT_TRUE(read.ok() && *read == expected.substr(offset, kSize));
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
}

TEST(ChdImageFunctionTest, SeveralThreadsMayRead) {
  std::string image = Noise(kSectors * 2352);
  ASSERT_OK_AND_ASSIGN(std::string chd, ChdOf(image));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> piece,
      OpenOwning(ChdImageFunction(), ChdImageParameters(0, image.size()),
                 Own(InMemory(chd))));
  ExpectThreadsRead(*piece, image);
}

TEST(SubchannelFunctionTest, SeveralThreadsMayRead) {
  // Two blocks, of which the reader keeps one.
  std::string original = Noise(16'384 * 96 + 100'000);
  ASSERT_OK_AND_ASSIGN(std::string packed, SubchannelOf(original));
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(SubchannelFunction(), "", Own(InMemory(packed))));
  ExpectThreadsRead(*bytes, original);
}

TEST(DiscFunctionsTest, DamageOfTheInputIsAnError) {
  std::string image = Noise(kSectors * 2352);
  ASSERT_OK_AND_ASSIGN(std::string chd, ChdOf(image));
  // Within the hunks.
  size_t bad = chd.size() / 2;
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> piece,
      OpenOwning(ChdImageFunction(), ChdImageParameters(0, image.size()),
                 Own(std::make_unique<MemoryBytes>(chd, bad))));
  EXPECT_THAT(ReadAll(*piece), StatusIs(absl::StatusCode::kUnavailable));

  ASSERT_OK_AND_ASSIGN(std::string packed, SubchannelOf(Noise(1000)));
  packed.back() ^= 1;
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      OpenOwning(SubchannelFunction(), "", Own(InMemory(packed))));
  EXPECT_THAT(ReadAll(*bytes), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ChdImageFunctionTest, ABadRecipeIsAnError) {
  std::unique_ptr<const Function> function = ChdImageFunction();
  ASSERT_OK_AND_ASSIGN(std::string chd, ChdOf(Noise(kSectors * 2352)));
  std::string all = ChdImageParameters(0, kSectors * 2352);
  EXPECT_THAT(OpenOwning(*function, all, {}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, all, Own(InMemory(chd), InMemory(chd))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, all.substr(1), Own(InMemory(chd))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, all, Own(InMemory("not a CHD"))),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(OpenOwning(*function, ChdImageParameters(1, kSectors * 2352),
                         Own(InMemory(chd))),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(OpenOwning(*function, ChdImageParameters(~uint64_t{0}, 2),
                         Own(InMemory(chd))),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(SubchannelFunctionTest, GivesTheOriginal) {
  std::string original = Noise(1000);
  ASSERT_OK_AND_ASSIGN(std::string packed, SubchannelOf(original));
  std::unique_ptr<const Function> function = SubchannelFunction();
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenOwning(*function, "", Own(InMemory(packed))));
  EXPECT_EQ(bytes->size(), original.size());
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(original));
  EXPECT_THAT(ReadText(*bytes, 1000, 1),
              StatusIs(absl::StatusCode::kOutOfRange));

  EXPECT_THAT(OpenOwning(*function, "a", Own(InMemory(packed))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(*function, "", {}),
              StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
