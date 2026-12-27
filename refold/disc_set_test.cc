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
using ::testing::Field;
using ::testing::Optional;
using ::testing::SizeIs;
using TrackType = CdSheet::TrackType;

constexpr std::string_view kDiscs = "refold/testonly/discs/";

// The files that a sheet names, with the content that each has.
struct Files {
  std::vector<std::string> contents;
  std::vector<bedrock::FileDescriptor> open;
  std::vector<DiscFile> of_sheet;
};

absl::StatusOr<Files> OpenFiles(std::vector<std::string> contents) {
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
    files.of_sheet.push_back(
        {.file = files.open[i], .size = files.contents[i].size()});
  }
  return files;
}

absl::StatusOr<std::string> ReadDisc(std::string_view name) {
  return bedrock::ReadFileToString(absl::StrCat(kDiscs, name));
}

// The CHD of the files, and each of them made again of its pieces.
absl::StatusOr<std::vector<std::string>> Restore(const DiscPlan &plan,
                                                 const Files &files) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  RETURN_IF_ERROR(WriteDisc(plan, files.of_sheet, out).status());
  ASSIGN_OR_RETURN(ChdReader chd, ChdReader::Open(out));
  std::vector<std::string> restored;
  for (size_t i = 0; i < plan.files.size(); ++i) {
    std::string &content = restored.emplace_back();
    for (const DiscPiece &piece : plan.files[i]) {
      if (piece.in_chd) {
        std::vector<uint8_t> bytes(piece.size);
        RETURN_IF_ERROR(chd.Read(piece.offset, bytes));
        content.append(bytes.begin(), bytes.end());
      } else {
        // Nothing but its own place in the file.
        EXPECT_EQ(piece.offset, content.size());
        content += files.contents[i].substr(piece.offset, piece.size);
      }
    }
  }
  return restored;
}

class DiscSetTest : public testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Sheets, DiscSetTest,
                         testing::Values("full.cue", "gapless.cue", "gaps.cue",
                                         "hidden_track.cue", "mixed.cue",
                                         "waves.cue", "gd.gdi", "clone.ccd"),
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
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles(contents));

  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> restored, Restore(plan, files));
  ASSERT_EQ(restored.size(), contents.size());
  for (size_t i = 0; i < contents.size(); ++i) {
    EXPECT_TRUE(restored[i] == contents[i]) << "file " << i;
    bool is_wave = disc.sheet.files[i].kind == CdSheet::FileKind::kAudioFile;
    if (is_wave) {
      // The header, the sectors, and the rest.
      EXPECT_THAT(plan.files[i],
                  ElementsAre(DiscPiece{.offset = 0, .size = 44},
                              Field(&DiscPiece::in_chd, true),
                              Field(&DiscPiece::size, 100 + 12)));
    } else {
      EXPECT_THAT(plan.files[i], ElementsAre(Field(&DiscPiece::in_chd, true)));
    }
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
    ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({content}));
    ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
    EXPECT_THAT(plan.tracks,
                ElementsAre(ChdTrack{
                    .type = type, .sector_bytes = 2352, .sectors = 5}));
    EXPECT_THAT(
        plan.files,
        ElementsAre(ElementsAre(DiscPiece{.in_chd = true, .size = 5 * 2352})));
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
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({content}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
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
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({std::string(2352, '\2')}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  EXPECT_EQ(plan.tracks[0].type, TrackType::kMode1);
}

// The bytes of 10 sectors, none like another.
std::string TenSectors(uint32_t seed) {
  std::mt19937 random(seed);
  std::string bytes(10 * 2352, '\0');
  std::ranges::generate(bytes, [&] { return static_cast<char>(random()); });
  return bytes;
}

TEST(PlanDiscTest, OtherAudioFilesStayAsTheyAre) {
  // The gap of track 2 is in the file before its own, as some programs do it.
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.cue", R"(
FILE "1.bin" BINARY
TRACK 01 AUDIO
INDEX 01 00:00:00
TRACK 02 AUDIO
INDEX 00 00:00:08
FILE "2.mp3" MP3
INDEX 01 00:00:00
FILE "3.bin" BINARY
TRACK 03 AUDIO
INDEX 01 00:00:00
)"));
  ASSERT_OK_AND_ASSIGN(Files files,
                       OpenFiles({TenSectors(1), "not WAVE", TenSectors(2)}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  constexpr ChdTrack kTrack = {
      .type = TrackType::kAudio, .sector_bytes = 2352, .sectors = 10};
  EXPECT_THAT(plan.tracks, ElementsAre(kTrack, kTrack));
  EXPECT_THAT(plan.files[1], ElementsAre(DiscPiece{.size = 8}));
  EXPECT_THAT(Restore(plan, files), IsOkAndHolds(files.contents));
}

TEST(PlanDiscTest, ATrackStaysWithoutItsGapInAnotherFile) {
  // The first file is the start of what was one, and the last is named twice.
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.cue", R"(
FILE "1.bin" BINARY
TRACK 01 AUDIO
INDEX 01 00:00:00
TRACK 02 AUDIO
INDEX 00 00:00:08
FILE "2.bin" BINARY
INDEX 01 00:00:00
FILE "2.bin" BINARY
TRACK 03 AUDIO
INDEX 01 00:00:00
)"));
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({std::string(100, 'a'),
                                               TenSectors(1), TenSectors(1)}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  EXPECT_THAT(plan.tracks, SizeIs(2));
  EXPECT_THAT(plan.files[0], ElementsAre(DiscPiece{.size = 100}));
  EXPECT_THAT(Restore(plan, files), IsOkAndHolds(files.contents));
}

TEST(PlanDiscTest, AFileWithSectorsOfTwoSizesIsNotCut) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.cue", R"(
FILE "1.bin" BINARY
TRACK 01 MODE1/2048
INDEX 01 00:00:00
TRACK 02 AUDIO
INDEX 01 00:00:05
)"));
  std::string content = TenSectors(1).substr(0, 5 * 2048 + 2 * 2352);
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({content}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  EXPECT_THAT(plan.files[0], SizeIs(1));
  EXPECT_THAT(Restore(plan, files), IsOkAndHolds(files.contents));
  ASSERT_OK_AND_ASSIGN(files, OpenFiles({content + "a"}));
  EXPECT_THAT(PlanDisc(disc.sheet, files.of_sheet),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(PlanDiscTest, AFileMayEndWithinASector) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.ccd", kCcd));
  std::string image = TenSectors(1) + std::string(1456, 'a');
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({image}));
  ASSERT_OK_AND_ASSIGN(DiscPlan plan, PlanDisc(disc.sheet, files.of_sheet));
  EXPECT_THAT(plan.files[0],
              ElementsAre(DiscPiece{.in_chd = true, .size = 23'520},
                          DiscPiece{.offset = 23'520, .size = 1456}));
  EXPECT_THAT(Restore(plan, files), IsOkAndHolds(files.contents));
}

TEST(PlanDiscTest, ASheetOfOtherAudioAloneIsRefused) {
  ASSERT_OK_AND_ASSIGN(
      DiscSheet disc,
      ParseDiscSheet("a.cue",
                     "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"));
  ASSERT_OK_AND_ASSIGN(Files files, OpenFiles({"fLaC and more"}));
  EXPECT_THAT(PlanDisc(disc.sheet, files.of_sheet),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(PlanDiscTest, FilesOfTheWrongLengthAreRefused) {
  ASSERT_OK_AND_ASSIGN(DiscSheet disc, ParseDiscSheet("a.ccd", kCcd));
  ASSERT_OK_AND_ASSIGN(Files none, OpenFiles({}));
  EXPECT_THAT(PlanDisc(disc.sheet, none.of_sheet),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(Files empty, OpenFiles({""}));
  EXPECT_THAT(PlanDisc(disc.sheet, empty.of_sheet),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
