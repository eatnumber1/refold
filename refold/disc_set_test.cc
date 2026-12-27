// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_set.h"

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sheet.h"
#include "refold/chd_reader.h"
#include "refold/chd_track.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Optional;
using TrackType = CdSheet::TrackType;

constexpr std::string_view kDiscs = "refold/testonly/discs/";

// The files that a sheet names, with the content that each has.
struct Files {
  std::vector<std::string> contents;
  std::vector<bedrock::FileDescriptor> open;
  std::vector<DiscFile> of_sheet;
  std::optional<DiscFile> subchannel;

  const DiscFile *subchannel_or_null() const {
    return subchannel.has_value() ? &*subchannel : nullptr;
  }
};

absl::StatusOr<Files> OpenFiles(std::vector<std::string> contents,
                                bool has_subchannel) {
  Files files;
  files.contents = std::move(contents);
  for (size_t i = 0; i < files.contents.size(); ++i) {
    std::string path = absl::StrCat(testing::TempDir(), "/", i);
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, files.contents[i]));
    ASSIGN_OR_RETURN(
        bedrock::FileDescriptor file,
        bedrock::syscalls::openat(bedrock::DirFd::kCwd, path, O_RDONLY));
    files.open.push_back(std::move(file));
  }
  // Now that no descriptor moves any more.
  for (size_t i = 0; i < files.open.size(); ++i) {
    DiscFile file = {.file = files.open[i], .size = files.contents[i].size()};
    if (has_subchannel && i + 1 == files.open.size()) {
      files.subchannel.emplace(file);
    } else {
      files.of_sheet.push_back(file);
    }
  }
  return files;
}

absl::StatusOr<std::string> ReadDisc(std::string_view name) {
  return bedrock::ReadFileToString(absl::StrCat(kDiscs, name));
}

absl::StatusOr<std::string> ReadFrom(ChdReader &chd, const DiscRange &range,
                                     uint64_t offset, size_t size) {
  std::vector<uint8_t> bytes(size);
  RETURN_IF_ERROR(ReadDiscFile(chd, range, offset, bytes));
  return std::string(bytes.begin(), bytes.end());
}

class DiscSetTest : public testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Sheets, DiscSetTest,
                         testing::Values("full.cue", "gapless.cue", "gaps.cue",
                                         "hidden_track.cue", "mixed.cue",
                                         "gd.gdi", "clone.ccd"),
                         [](const auto &test) {
                           return std::string(
                               test.param.substr(0, test.param.find('.')));
                         });

TEST_P(DiscSetTest, EachFileComesBack) {
  ASSERT_OK_AND_ASSIGN(std::string text, ReadDisc(GetParam()));
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet(GetParam(), text));
  std::vector<std::string> contents;
  for (const CdSheet::File &file : disc.sheet.files) {
    ASSERT_OK_AND_ASSIGN(std::string content, ReadDisc(file.name));
    contents.push_back(content);
  }
  EXPECT_EQ(disc.subchannel_name.has_value(), GetParam() == "clone.ccd");
  if (disc.subchannel_name.has_value()) {
    ASSERT_OK_AND_ASSIGN(std::string content, ReadDisc(*disc.subchannel_name));
    contents.push_back(content);
  }
  ASSERT_OK_AND_ASSIGN(Files files,
                       OpenFiles(contents, disc.subchannel_name.has_value()));

  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet,
                                               files.subchannel_or_null()));
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  ASSERT_THAT(WriteDisc(plan, files.of_sheet, files.subchannel_or_null(), out),
              IsOk());

  ASSERT_OK_AND_ASSIGN(ChdReader chd, ChdReader::Open(out));
  ASSERT_EQ(plan.ranges.size(), contents.size());
  std::mt19937 random(6);
  for (size_t i = 0; i < contents.size(); ++i) {
    const std::string &content = contents[i];
    ASSERT_OK_AND_ASSIGN(std::string read,
                         ReadFrom(chd, plan.ranges[i], 0, content.size()));
    EXPECT_TRUE(read == content) << "file " << i;
    for (int j = 0; j < 20; ++j) {
      size_t offset = random() % content.size();
      size_t size = std::min<size_t>(random() % 5000, content.size() - offset);
      ASSERT_OK_AND_ASSIGN(read, ReadFrom(chd, plan.ranges[i], offset, size));
      ASSERT_TRUE(read == content.substr(offset, size))
          << size << " bytes at " << offset << " of file " << i;
    }
    // The next file begins there.
    EXPECT_THAT(ReadFrom(chd, plan.ranges[i], content.size() - 1, 2),
                StatusIs(absl::StatusCode::kOutOfRange));
  }
}

TEST(ParseDiscSheetTest, TheExtensionSaysWhatItIs) {
  constexpr std::string_view kCue =
      "FILE \"a\" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n";
  EXPECT_THAT(ParseDiscSheet("A.CUE", kCue), IsOk());
  EXPECT_THAT(ParseDiscSheet("a.gdi", kCue),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseDiscSheet("a.toc", kCue),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FindDiscFileTest, FindsWhatTheSheetMeans) {
  const std::vector<std::string> kNames = {"a.bin", "Track 1.BIN", "B.bin",
                                           "b.bin"};
  EXPECT_THAT(FindDiscFile("a.bin", kNames), Optional(0));
  EXPECT_THAT(FindDiscFile("track 1.bin", kNames), Optional(1));
  EXPECT_THAT(FindDiscFile("C:\\discs\\A.bin", kNames), Optional(0));
  EXPECT_THAT(FindDiscFile("../discs/A.bin", kNames), Optional(0));
  EXPECT_THAT(FindDiscFile("b.bin", kNames), Optional(3));
  EXPECT_THAT(FindDiscFile("discs/b.bin", kNames), Optional(3));
  // Two that it could be, and none.
  EXPECT_EQ(FindDiscFile("B.BIN", kNames), std::nullopt);
  EXPECT_EQ(FindDiscFile("c.bin", kNames), std::nullopt);
}

TEST(FindDiscFileTest, TheWholeNameComesFirst) {
  const std::vector<std::string> kNames = {"DC.img", "AC\\DC.img"};
  EXPECT_THAT(FindDiscFile("AC\\DC.img", kNames), Optional(1));
}

TEST(FindDiscFileTest, FindsAllFilesOfASheet) {
  const std::vector<std::string> kNames = {"b.bin", "a.bin"};
  CdSheet sheet;
  sheet.files = {{.name = "A.bin"}, {.name = "b.bin"}, {.name = "A.bin"}};
  EXPECT_THAT(FindDiscFiles(sheet, kNames), IsOkAndHolds(ElementsAre(1, 0, 1)));
  sheet.files = {{.name = "1/a.bin"}, {.name = "2/a.bin"}};
  EXPECT_THAT(FindDiscFiles(sheet, kNames),
              StatusIs(absl::StatusCode::kInvalidArgument));
  sheet.files = {{.name = "b.bin"}, {.name = "c.bin"}};
  EXPECT_THAT(FindDiscFiles(sheet, kNames),
              StatusIs(absl::StatusCode::kNotFound));
}

// A CloneCD file with one data track, whose mode it does not give.
constexpr std::string_view kCcd = R"([CloneCD]
Version=3
[Disc]
TocEntries=1
Sessions=1
[Session 1]
PreGapMode=1
[Entry 0]
Session=1
Point=0x01
ADR=0x01
Control=0x04
PLBA=0
)";

TEST(PlanDiscTest, TheFirstSectorSaysWhichModeATrackHas) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.ccd", kCcd));
  EXPECT_THAT(disc.subchannel_name, Optional(std::string("a.sub")));
  for (auto [mode, type] :
       {std::pair('\1', TrackType::kMode1), std::pair('\2', TrackType::kMode2),
        std::pair('\7', TrackType::kMode1)}) {
    std::string content(5 * 2352, '\0');
    content[15] = mode;
    ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({content}, false));
    ASSERT_OK_AND_ASSIGN(DiscPlan plan,
                         PlanDisc(disc.sheet, files.of_sheet, nullptr));
    EXPECT_THAT(plan.tracks,
                ElementsAre(ChdTrack{
                    .type = type, .sector_bytes = 2352, .sectors = 5}));
    EXPECT_THAT(plan.ranges, ElementsAre(DiscRange{.size = 5 * 2352}));
  }
}

TEST(PlanDiscTest, EachTrackHasItsOwnMode) {
  constexpr std::string_view kSecond =
      "[Entry 1]\nSession=1\nPoint=0x02\nADR=0x01\nControl=0x04\nPLBA=3\n";
  std::string text =
      absl::StrReplaceAll(kCcd, {{"TocEntries=1", "TocEntries=2"}});
  ASSERT_OK_AND_ASSIGN(DiscSheet disc,
                       ParseDiscSheet("a.ccd", absl::StrCat(text, kSecond)));
  std::string content(5 * 2352, '\1');
  content[3 * 2352 + 15] = '\2';
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({content}, false));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan,
                       PlanDisc(disc.sheet, files.of_sheet, nullptr));
  EXPECT_THAT(plan.tracks, ElementsAre(ChdTrack{.type = TrackType::kMode1,
                                                .sector_bytes = 2352,
                                                .sectors = 3},
                                       ChdTrack{.type = TrackType::kMode2,
                                                .sector_bytes = 2352,
                                                .sectors = 2}));
}

// chdman makes nothing else of it.
TEST(PlanDiscTest, ADataTrackOfAGdiHasMode1) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc,
                       ParseDiscSheet("a.gdi", "1\n1 0 4 2352 a 0\n"));
  ASSERT_OK_AND_ASSIGN(Files files,
                       OpenFiles({std::string(2352, '\2')}, false));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan,
                       PlanDisc(disc.sheet, files.of_sheet, nullptr));
  EXPECT_EQ(plan.tracks[0].type, TrackType::kMode1);
}

TEST(PlanDiscTest, FilesOfTheWrongLengthAreRefused) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.ccd", kCcd));
  std::string image(5 * 2352, '\1');
  ASSERT_OK_AND_ASSIGN(Files none, OpenFiles({}, false));
  EXPECT_THAT(PlanDisc(disc.sheet, none.of_sheet, nullptr),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(Files empty, OpenFiles({""}, false));
  EXPECT_THAT(PlanDisc(disc.sheet, empty.of_sheet, nullptr),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Data for four of five sectors.
  ASSERT_OK_AND_ASSIGN(Files files,
                       OpenFiles({image, std::string(4 * 96, '\0')}, true));
  EXPECT_THAT(PlanDisc(disc.sheet, files.of_sheet, files.subchannel_or_null()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
