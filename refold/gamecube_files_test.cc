// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_files.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_gamecube.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

std::string Number(size_t number) {
  std::string bytes;
  for (int shift = 24; shift >= 0; shift -= 8) {
    bytes += static_cast<char>(number >> shift & 0xFF);
  }
  return bytes;
}

struct File {
  std::string_view name;
  std::string contents;
};

// No more of a disc than its table and its files.
std::string DiscOf(const std::vector<File> &files) {
  constexpr size_t kTable = 0x440;
  constexpr size_t kFiles = 0x3000;
  std::string names;
  std::string contents;
  // The root, and a directory.
  std::string entries =
      absl::StrCat(Number(1 << 24), Number(0), Number(files.size() + 2),
                   Number(1 << 24), Number(0), Number(files.size() + 2));
  for (const File &file : files) {
    absl::StrAppend(&entries, Number(names.size()),
                    Number(kFiles + contents.size()),
                    Number(file.contents.size()));
    absl::StrAppend(&names, file.name, std::string_view("\0", 1));
    contents += file.contents;
  }
  std::string table = entries + names;
  std::string disc(0x424, '\0');
  absl::StrAppend(&disc, Number(kTable), Number(table.size()));
  disc.resize(kTable);
  disc += table;
  disc.resize(kFiles);
  return disc + contents;
}

TEST(GameCubeFilesTest, SortsByTheEndsOfNames) {
  std::string disc = DiscOf({{.name = "a.dsp", .contents = "abc"},
                             {.name = "b.tar.GZ", .contents = "0123456789"},
                             {.name = "none", .contents = "x"},
                             {.name = "empty.txt", .contents = ""},
                             {.name = "c.DSP", .contents = "de"}});
  std::unique_ptr<const Bytes> image = InMemory(disc);
  ASSERT_OK_AND_ASSIGN(std::vector<FilesOfAKind> kinds,
                       SortGameCubeFiles(*image, 100));
  ASSERT_THAT(kinds, SizeIs(3));
  EXPECT_EQ(kinds[0].kind, ".gz");
  EXPECT_EQ(kinds[1].kind, ".dsp");
  EXPECT_EQ(kinds[1].size, 5U);
  EXPECT_THAT(ReadAll(*kinds[1].sample), IsOkAndHolds("abcde"));
  EXPECT_EQ(kinds[2].kind, "other");
}

TEST(GameCubeFilesTest, NoKindSaysWhatAFileIsCalled) {
  std::string disc = DiscOf({{.name = "readme.The Game", .contents = "a"},
                             {.name = "readme.The", .contents = "b"},
                             {.name = "readme.a b", .contents = "c"},
                             {.name = ".name", .contents = "d"},
                             {.name = "point.", .contents = "e"},
                             {.name = "a.b1234", .contents = "f"}});
  std::unique_ptr<const Bytes> image = InMemory(disc);
  ASSERT_OK_AND_ASSIGN(std::vector<FilesOfAKind> kinds,
                       SortGameCubeFiles(*image, 100));
  ASSERT_THAT(kinds, SizeIs(2));
  EXPECT_EQ(kinds[0].kind, "other");
  EXPECT_THAT(ReadAll(*kinds[0].sample), IsOkAndHolds("acdef"));
  EXPECT_EQ(kinds[1].kind, ".the");
}

TEST(GameCubeFilesTest, ASampleIsOfAllOverTheFiles) {
  std::string contents;
  for (int i = 0; i < 100; ++i) contents += absl::StrFormat("%08d", i);
  std::string disc = DiscOf({{.name = "a.x", .contents = contents.substr(0, 9)},
                             {.name = "b.x", .contents = contents.substr(9)}});
  std::unique_ptr<const Bytes> image = InMemory(disc);
  ASSERT_OK_AND_ASSIGN(std::vector<FilesOfAKind> kinds,
                       SortGameCubeFiles(*image, 150));
  ASSERT_THAT(kinds, SizeIs(1));
  EXPECT_EQ(kinds[0].size, 800U);
  // Stretches of 32 bytes, at multiples of 32.
  EXPECT_THAT(ReadAll(*kinds[0].sample),
              IsOkAndHolds(absl::StrCat(
                  contents.substr(0, 32), contents.substr(256, 32),
                  contents.substr(512, 32), contents.substr(768, 32))));
}

TEST(GameCubeFilesTest, SortsOnlyWhatTheStoreKeeps) {
  // Its first file is padding, and one has two names.
  FakeGameCube fake;
  fake.files = MakeGameFiles(3, 100'000);
  fake.padding_file = 0;
  std::string disc = MakeGameCube(fake);
  size_t table = static_cast<size_t>(0x14000);
  disc.replace(table + 4 * 12 + 4, 8, disc.substr(table + 3 * 12 + 4, 8));
  std::unique_ptr<const Bytes> image = InMemory(disc);
  ASSERT_OK_AND_ASSIGN(std::vector<FilesOfAKind> kinds,
                       SortGameCubeFiles(*image, 1 << 20));
  ASSERT_THAT(kinds, SizeIs(2));
  EXPECT_EQ(kinds[0].kind, "other");
  EXPECT_THAT(ReadAll(*kinds[0].sample), IsOkAndHolds(fake.files[1]));
  EXPECT_EQ(kinds[1].kind, "program");
  // The loader, and the two sections of the main program.
  EXPECT_EQ(kinds[1].size, 0x1800U + 0x9000U + 0x1000U);
}

TEST(GameCubeFilesTest, RefusesADamagedTable) {
  std::string disc = DiscOf({{.name = "a.x", .contents = "0123456789"}});
  auto with = [&](size_t at, size_t number) {
    return std::string(disc).replace(at, 4, Number(number));
  };
  for (const auto &damaged :
       {with(0x424, disc.size()), with(0x428, disc.size()), with(0x428, 11),
        with(0x440 + 8, 1000), with(0x440 + 24, 1000),
        with(0x440 + 28, 1 << 30), with(0x440 + 32, 11)}) {
    EXPECT_THAT(SortGameCubeFiles(*InMemory(damaged), 8),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace refold
