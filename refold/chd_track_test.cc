// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chd_track.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sheet.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

using TrackType = CdSheet::TrackType;

TEST(ChdTrackTest, WritesTheTextThatChdmanWrites) {
  EXPECT_THAT(
      FormatChdTrack(
          1, {.type = TrackType::kMode1, .sector_bytes = 2352, .sectors = 302}),
      IsOkAndHolds("TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:302 PREGAP:0 "
                   "PGTYPE:MODE1 PGSUB:NONE POSTGAP:0"));
  EXPECT_THAT(
      FormatChdTrack(12, {.type = TrackType::kAudio,
                          .sector_bytes = 2352,
                          .sectors = 500,
                          .pregap = 150,
                          .pregap_in_image = true,
                          .postgap = 7}),
      IsOkAndHolds("TRACK:12 TYPE:AUDIO SUBTYPE:NONE FRAMES:500 PREGAP:150 "
                   "PGTYPE:VAUDIO PGSUB:NONE POSTGAP:7"));
  EXPECT_THAT(
      FormatChdTrack(2, {.type = TrackType::kAudio,
                         .sector_bytes = 2352,
                         .sectors = 500,
                         .pregap = 150}),
      IsOkAndHolds("TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:500 PREGAP:150 "
                   "PGTYPE:MODE1 PGSUB:NONE POSTGAP:0"));
}

TEST(ChdTrackTest, ReadsWhatItWrites) {
  uint32_t number = 0;
  for (ChdTrack track : {
           ChdTrack{.type = TrackType::kMode1, .sector_bytes = 2048},
           ChdTrack{.type = TrackType::kMode1, .sector_bytes = 2352},
           ChdTrack{.type = TrackType::kMode2, .sector_bytes = 2048},
           ChdTrack{.type = TrackType::kMode2, .sector_bytes = 2324},
           ChdTrack{.type = TrackType::kMode2, .sector_bytes = 2336},
           ChdTrack{.type = TrackType::kMode2, .sector_bytes = 2352},
           ChdTrack{.type = TrackType::kAudio, .sector_bytes = 2352},
       }) {
    ++number;
    SCOPED_TRACE(number);
    track.sectors = 1000;
    track.pregap = 100 + number;
    track.pregap_in_image = number % 2 == 0;
    track.postgap = number;
    ASSERT_OK_AND_ASSIGN(std::string text, FormatChdTrack(number, track));
    EXPECT_THAT(ParseChdTrack(number, text), IsOkAndHolds(track));
  }
}

TEST(ChdTrackTest, NamesTheSubchannelData) {
  ChdTrack track = {.type = TrackType::kAudio,
                    .sector_bytes = 2352,
                    .sectors = 9,
                    .subchannel = ChdTrack::Subchannel::kRwRaw};
  constexpr std::string_view kText =
      "TRACK:1 TYPE:AUDIO SUBTYPE:RW_RAW FRAMES:9 PREGAP:0 PGTYPE:MODE1 "
      "PGSUB:NONE POSTGAP:0";
  EXPECT_THAT(FormatChdTrack(1, track), IsOkAndHolds(kText));
  EXPECT_THAT(ParseChdTrack(1, kText), IsOkAndHolds(track));
  track.subchannel = ChdTrack::Subchannel::kRw;
  EXPECT_THAT(ParseChdTrack(1, "TRACK:1 TYPE:AUDIO SUBTYPE:RW FRAMES:9"),
              IsOkAndHolds(track));
}

TEST(ChdTrackTest, ATrackOfAGdRomHasPadding) {
  constexpr ChdTrack kTrack = {.type = TrackType::kMode1,
                               .sector_bytes = 2352,
                               .sectors = 40,
                               .gd_padding = 150};
  constexpr std::string_view kText =
      "TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:190 PAD:150 PREGAP:0 "
      "PGTYPE:MODE1 PGSUB:NONE POSTGAP:0";
  EXPECT_THAT(FormatChdTrack(1, kTrack), IsOkAndHolds(kText));
  EXPECT_THAT(ParseChdTrack(1, kText), IsOkAndHolds(kTrack));
  EXPECT_EQ(kTrack.padded_frames(), 192);
  EXPECT_EQ(kTrack.image_bytes(), 40 * 2352);
  ChdTrack longest = kTrack;
  longest.gd_padding = std::numeric_limits<int32_t>::max() - 39;
  EXPECT_THAT(FormatChdTrack(1, longest),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // More padding than there are frames.
  EXPECT_THAT(
      ParseChdTrack(1, "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:9 PAD:10"),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ChdTrackTest, TheTracksOfAGdiArePaddedToTheNext) {
  ASSERT_OK_AND_ASSIGN(CdSheet sheet,
                       ParseGdi("3\n1 0 4 2048 a 0\n2 40 0 2352 b 0\n"
                                "3 45000 4 2352 c 0\n"));
  EXPECT_THAT(
      ChdTracksOf(sheet, std::vector<uint64_t>{40 * 2048, 9 * 2352, 7 * 2352}),
      IsOkAndHolds(ElementsAre(ChdTrack{.type = TrackType::kMode1,
                                        .sector_bytes = 2048,
                                        .sectors = 40,
                                        .gd_padding = 0},
                               ChdTrack{.type = TrackType::kAudio,
                                        .sector_bytes = 2352,
                                        .sectors = 9,
                                        .gd_padding = 45'000 - 49},
                               ChdTrack{.type = TrackType::kMode1,
                                        .sector_bytes = 2352,
                                        .sectors = 7,
                                        .gd_padding = 0})));
  // The first is a sector too long, which chdman cuts off.
  EXPECT_THAT(
      ChdTracksOf(sheet, std::vector<uint64_t>{41 * 2048, 9 * 2352, 7 * 2352}),
      StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ChdTrackTest, ReadsTheOldFormWithoutGaps) {
  ASSERT_OK_AND_ASSIGN(
      ChdTrack track,
      ParseChdTrack(2, "TRACK:2 TYPE:MODE2/2352 SUBTYPE:NONE FRAMES:9"));
  EXPECT_EQ(track, (ChdTrack{.type = TrackType::kMode2,
                             .sector_bytes = 2352,
                             .sectors = 9}));
}

TEST(ChdTrackTest, RefusesATextThatItCannotServe) {
  for (std::string_view text : {
           "",
           "TRACK:2 TYPE:AUDIO SUBTYPE:NONE FRAMES:9",
           "TRACK:1 TYPE:AUDIO SUBTYPE:NONE",
           "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:-9",
           "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:4294967296",
           "TRACK:1 TYPE:AUDIO SUBTYPE:NONE FRAMES:9 PREGAP:x",
           "TRACK:1 TYPE:VINYL SUBTYPE:NONE FRAMES:9",
           "TRACK:1 TYPE:AUDIO SUBTYPE:XY FRAMES:9",
           "TRACK:1 TYPE:AUDIO FRAMES:9",
       }) {
    EXPECT_THAT(ParseChdTrack(1, text), StatusIs(absl::StatusCode::kDataLoss))
        << text;
  }
}

TEST(ChdTrackTest, RefusesATrackThatACHDCannotDescribe) {
  for (const ChdTrack &track : {
           ChdTrack{.type = TrackType::kAudio, .sector_bytes = 2352},
           ChdTrack{
               .type = TrackType::kCdg, .sector_bytes = 2448, .sectors = 1},
           ChdTrack{
               .type = TrackType::kAudio, .sector_bytes = 2048, .sectors = 1},
           ChdTrack{.type = TrackType::kAudio,
                    .sector_bytes = 2352,
                    .sectors = 1,
                    .pregap = 2,
                    .pregap_in_image = true},
           ChdTrack{.type = TrackType::kAudio,
                    .sector_bytes = 2352,
                    .sectors = uint64_t{1} << 31},
       }) {
    EXPECT_THAT(FormatChdTrack(1, track),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

// The tracks of the sheet `cue`, whose files have these lengths in bytes.
absl::StatusOr<std::vector<ChdTrack>> TracksOf(std::string_view cue,
                                               std::vector<uint64_t> bytes) {
  ASSIGN_OR_RETURN(CdSheet sheet, ParseCue(cue));
  return ChdTracksOf(sheet, bytes);
}

TEST(ChdTracksOfTest, OneFileWithGapsInItAndNot) {
  EXPECT_THAT(TracksOf(R"(FILE "a" BINARY
  TRACK 01 MODE1/2048
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    PREGAP 00:02:00
    POSTGAP 00:00:05
    INDEX 01 00:00:10
  TRACK 03 AUDIO
    INDEX 00 00:00:30
    INDEX 01 00:00:37
    INDEX 02 00:00:39
)",
                       {10 * 2048 + 40 * 2352}),
              IsOkAndHolds(ElementsAre(ChdTrack{.type = TrackType::kMode1,
                                                .sector_bytes = 2048,
                                                .sectors = 10},
                                       ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 20,
                                                .pregap = 150,
                                                .postgap = 5},
                                       ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 20,
                                                .pregap = 7,
                                                .pregap_in_image = true})));
}

TEST(ChdTracksOfTest, AFileForEachTrack) {
  constexpr std::string_view kCue = R"(FILE "a" BINARY
  TRACK 01 AUDIO
    INDEX 00 00:00:00
    INDEX 01 00:00:09
FILE "b" BINARY
  TRACK 02 AUDIO
    INDEX 01 00:00:00
)";
  EXPECT_THAT(TracksOf(kCue, {20 * 2352, 30 * 2352}),
              IsOkAndHolds(ElementsAre(ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 20,
                                                .pregap = 9,
                                                .pregap_in_image = true},
                                       ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 30})));
  // An index at or past the end of its file.
  EXPECT_THAT(TracksOf(kCue, {9 * 2352, 30 * 2352}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(TracksOf(kCue, {20 * 2352, 0}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Not a length for each file.
  EXPECT_THAT(TracksOf(kCue, {20 * 2352}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Some bytes over.
  EXPECT_THAT(TracksOf(kCue, {20 * 2352 + 1, 30 * 2352}),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ChdTracksOfTest, ATrackAfterAFileOfSeveral) {
  // chdman 0.283 has the wrong place for track 3 here, so no fake disc is so.
  auto audio = [](uint64_t sectors) {
    return ChdTrack{
        .type = TrackType::kAudio, .sector_bytes = 2352, .sectors = sectors};
  };
  EXPECT_THAT(
      TracksOf(R"(FILE "a" BINARY
  TRACK 01 AUDIO
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    INDEX 01 00:00:40
FILE "b" BINARY
  TRACK 03 AUDIO
    INDEX 01 00:00:00
  TRACK 04 AUDIO
    INDEX 01 00:00:05
)",
               {70 * 2352, 20 * 2352}),
      IsOkAndHolds(ElementsAre(audio(40), audio(30), audio(5), audio(15))));
}

TEST(ChdTracksOfTest, AGapAtTheEndOfTheFileBeforeItsTrack) {
  constexpr std::string_view kCue = R"(FILE "a" BINARY
  TRACK 01 AUDIO
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    INDEX 00 00:00:50
FILE "b" BINARY
    INDEX 01 00:00:00
    INDEX 02 00:00:08
  TRACK 03 AUDIO
    INDEX 01 00:00:20
)";
  EXPECT_THAT(TracksOf(kCue, {60 * 2352, 45 * 2352}),
              IsOkAndHolds(ElementsAre(ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 50},
                                       ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 30,
                                                .pregap = 10,
                                                .pregap_in_image = true},
                                       ChdTrack{.type = TrackType::kAudio,
                                                .sector_bytes = 2352,
                                                .sectors = 25})));
  EXPECT_THAT(TracksOf(kCue, {60 * 2352 + 4, 45 * 2352}),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ChdTracksOfTest, CdiIsOfMode2) {
  EXPECT_THAT(
      TracksOf("FILE a BINARY\nTRACK 01 CDI/2352\nINDEX 01 00:00:00\n",
               {9 * 2352}),
      IsOkAndHolds(ElementsAre(ChdTrack{
          .type = TrackType::kMode2, .sector_bytes = 2352, .sectors = 9})));
}

TEST(ChdTracksOfTest, RefusesALayoutThatWouldNotGiveAllBytesBack) {
  constexpr uint64_t kFile = 100 * 2352;
  constexpr std::string_view kTrack = "TRACK 01 AUDIO\n";
  constexpr std::string_view kStart = "INDEX 01 00:00:00\n";
  constexpr std::string_view kFileA = "FILE \"a\" BINARY\n";
  constexpr std::string_view kFileB = "FILE \"b\" BINARY\n";
  struct Case {
    std::string cue;
    std::vector<uint64_t> bytes;
  };
  for (const Case &refused : {
           // Sectors before the first track, and before one in a 2nd file.
           Case{absl::StrCat(kFileA, kTrack, "INDEX 01 00:00:09\n"), {kFile}},
           Case{absl::StrCat(kFileA, kTrack, kStart, kFileB,
                             "TRACK 02 AUDIO\nINDEX 01 00:00:09\n"),
                {kFile, kFile}},
           // A track that goes on within the next file.
           Case{absl::StrCat(kFileA, kTrack, "INDEX 00 00:00:00\n", kFileB,
                             "INDEX 01 00:00:09\n"),
                {kFile, kFile}},
           // One with subchannel data.
           Case{absl::StrCat(kFileA, "TRACK 01 CDG\n", kStart), {100 * 2448}},
           // A gap in the file and another that is not.
           Case{absl::StrCat(kFileA, kTrack, "PREGAP 00:00:09\n",
                             "INDEX 00 00:00:00\nINDEX 01 00:00:09\n"),
                {kFile}},
           // A file of no track, and other files.
           Case{absl::StrCat(kFileA, kTrack, kStart, kFileB), {kFile, kFile}},
           Case{absl::StrCat(kFileB, kFileA, kTrack, kStart), {kFile, kFile}},
           Case{absl::StrCat("FILE \"a\" WAVE\n", kTrack, kStart), {kFile}},
           Case{absl::StrCat("FILE \"a\" MOTOROLA\n", kTrack, kStart), {kFile}},
       }) {
    EXPECT_THAT(TracksOf(refused.cue, refused.bytes),
                StatusIs(absl::StatusCode::kUnimplemented))
        << refused.cue;
  }
  // A CloneCD file need not say which mode a track has.
  CdSheet sheet;
  sheet.files.push_back({.name = "a"});
  sheet.tracks.push_back({.number = 1,
                          .type = TrackType::kData,
                          .sector_bytes = 2352,
                          .indexes = {{.number = 1}}});
  EXPECT_THAT(ChdTracksOf(sheet, std::vector<uint64_t>{kFile}),
              StatusIs(absl::StatusCode::kUnimplemented));

  // Two tracks at one place.
  EXPECT_THAT(
      TracksOf(absl::StrCat(kFileA, kTrack, kStart, "TRACK 02 AUDIO\n", kStart),
               {kFile}),
      StatusIs(absl::StatusCode::kInvalidArgument));
  // An index past the end of a file, in a track that goes on in the next.
  EXPECT_THAT(TracksOf(absl::StrCat(kFileA, kTrack,
                                    "INDEX 00 00:00:00\nINDEX 01 00:02:50\n",
                                    kFileB, "INDEX 02 00:00:00\n"),
                       {kFile, 3 * kFile}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // A track that begins past the end of the file.
  EXPECT_THAT(TracksOf(absl::StrCat(kFileA, kTrack, kStart,
                                    "TRACK 02 AUDIO\nINDEX 01 00:02:00\n"),
                       {kFile}),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
