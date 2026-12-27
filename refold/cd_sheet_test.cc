// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_sheet.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

using FileKind = CdSheet::FileKind;
using Index = CdSheet::Index;
using Track = CdSheet::Track;
using TrackType = CdSheet::TrackType;

constexpr std::string_view kMixedCue = R"(REM GENRE Test
CATALOG 1234567890123
PERFORMER "Nobody"
FILE "A disc.bin" BINARY
  TRACK 01 MODE1/2352
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    TITLE "A title with ""quotes"""
    FLAGS DCP
    ISRC ABCDE1234567
    PREGAP 00:02:00
    INDEX 01 01:02:03
  TRACK 03 AUDIO
    INDEX 00 02:00:00
    INDEX 01 02:01:74
    INDEX 02 03:00:00
    POSTGAP 00:00:01
)";

TEST(ParseCueTest, ReadsAMixedDiscInOneFile) {
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCue(kMixedCue));
  EXPECT_THAT(sheet.files,
              ElementsAre(CdSheet::File{.name = "A disc.bin",
                                        .kind = FileKind::kBinary}));
  EXPECT_THAT(
      sheet.tracks,
      ElementsAre(
          Track{.number = 1,
                .type = TrackType::kMode1,
                .sector_bytes = 2352,
                .indexes = {{.number = 1, .file = 0, .sector = 0}}},
          Track{.number = 2,
                .type = TrackType::kAudio,
                .sector_bytes = 2352,
                .pregap = 150,
                .indexes = {{.number = 1, .file = 0, .sector = 4653}}},
          Track{.number = 3,
                .type = TrackType::kAudio,
                .sector_bytes = 2352,
                .postgap = 1,
                .indexes = {{.number = 0, .file = 0, .sector = 9000},
                            {.number = 1, .file = 0, .sector = 9149},
                            {.number = 2, .file = 0, .sector = 13500}}}));
}

TEST(ParseCueTest, LineEndsCaseAndAByteOrderMarkDoNotMatter) {
  ASSERT_OK_AND_ASSIGN(CdSheet plain, ParseCue(kMixedCue));
  std::string other = absl::StrCat(
      "\xEF\xBB\xBF", absl::StrReplaceAll(kMixedCue, {{"\n", "\r\n\r\n"},
                                                      {"  ", "\t"},
                                                      {"TRACK", "Track"},
                                                      {"INDEX", "index"},
                                                      {"AUDIO", "audio"}}));
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCue(other));
  EXPECT_EQ(sheet.files, plain.files);
  EXPECT_EQ(sheet.tracks, plain.tracks);
}

TEST(ParseCueTest, ReadsAFileForEachTrack) {
  // The gap before track 2 is at the end of the first file, as some programs
  // write it.
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCue("FILE \"\xE9 1.wav\" WAVE\n"
                                               "TRACK 01 AUDIO\n"
                                               "INDEX 01 00:00:00\n"
                                               "TRACK 02 AUDIO\n"
                                               "INDEX 00 00:10:00\n"
                                               "FILE two.bin MOTOROLA\n"
                                               "INDEX 01 00:00:00\n"));
  EXPECT_THAT(
      sheet.files,
      ElementsAre(
          CdSheet::File{.name = "\xE9 1.wav", .kind = FileKind::kAudioFile},
          CdSheet::File{.name = "two.bin", .kind = FileKind::kMotorola}));
  ASSERT_THAT(sheet.tracks, SizeIs(2));
  EXPECT_THAT(sheet.tracks[1].indexes,
              ElementsAre(Index{.number = 0, .file = 0, .sector = 750},
                          Index{.number = 1, .file = 1, .sector = 0}));
}

TEST(ParseCueTest, TakesTheSessionsFromTheRemarks) {
  ASSERT_OK_AND_ASSIGN(
      CdSheet sheet,
      ParseCue("REM SESSION 01\nFILE a BINARY\n"
               "TRACK 01 AUDIO\nINDEX 01 00:00:00\nREM SESSION of 2004\n"
               "REM SESSION 02\nTRACK 02 MODE1/2352\nINDEX 01 00:02:00"));
  ASSERT_THAT(sheet.tracks, SizeIs(2));
  EXPECT_EQ(sheet.tracks[0].session, 1);
  EXPECT_EQ(sheet.tracks[1].session, 2);
}

TEST(ParseCueTest, PassesOverWhatIsNotAboutTheLayout) {
  std::string text =
      "FILE a MP3\nFILE b AIFF\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n";
  for (std::string_view command :
       {"ARRANGER", "CATALOG", "CDTEXTFILE", "COMPOSER", "FLAGS", "ISRC",
        "MESSAGE", "PERFORMER", "REM", "SONGWRITER", "TITLE"}) {
    absl::StrAppend(&text, command, " \"x\"\n");
  }
  text += '\x1A';
  text += '\0';
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCue(text));
  EXPECT_THAT(
      sheet.files,
      ElementsAre(CdSheet::File{.name = "a", .kind = FileKind::kAudioFile},
                  CdSheet::File{.name = "b", .kind = FileKind::kAudioFile}));
}

TEST(ParseCueTest, KnowsEveryTrackType) {
  struct Case {
    std::string_view name;
    TrackType type;
    uint32_t sector_bytes;
  };
  for (const Case &c : {Case{"AUDIO", TrackType::kAudio, 2352},
                        Case{"CDG", TrackType::kCdg, 2448},
                        Case{"MODE1/2048", TrackType::kMode1, 2048},
                        Case{"MODE1/2352", TrackType::kMode1, 2352},
                        Case{"MODE2/2048", TrackType::kMode2, 2048},
                        Case{"MODE2/2324", TrackType::kMode2, 2324},
                        Case{"MODE2/2336", TrackType::kMode2, 2336},
                        Case{"MODE2/2352", TrackType::kMode2, 2352},
                        Case{"CDI/2336", TrackType::kCdi, 2336},
                        Case{"CDI/2352", TrackType::kCdi, 2352}}) {
    SCOPED_TRACE(c.name);
    ASSERT_OK_AND_ASSIGN(
        CdSheet sheet, ParseCue(absl::StrCat("FILE a BINARY\nTRACK 1 ", c.name,
                                             "\nINDEX 1 0:0:0")));
    ASSERT_THAT(sheet.tracks, SizeIs(1));
    EXPECT_EQ(sheet.tracks[0].type, c.type);
    EXPECT_EQ(sheet.tracks[0].sector_bytes, c.sector_bytes);
  }
}

TEST(ParseCueTest, RefusesWhatItDoesNotUnderstand) {
  constexpr std::string_view kStart = "FILE a BINARY\nTRACK 01 AUDIO\n";
  for (std::string_view text : {
           "",
           "FILE a BINARY\n",
           "FILE a\nTRACK 01 AUDIO\nINDEX 01 00:00:00",
           "FILE a TAPE\nTRACK 01 AUDIO\nINDEX 01 00:00:00",
           "FILE \"a BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00",
           "TRACK 01 AUDIO\nINDEX 01 00:00:00",
           "FILE a BINARY\nINDEX 01 00:00:00",
           "FILE a BINARY\nPREGAP 00:00:00",
           "FILE a BINARY\nTRACK 00 AUDIO\nINDEX 01 00:00:00",
           "FILE a BINARY\nTRACK 100 AUDIO\nINDEX 01 00:00:00",
           "FILE a BINARY\nTRACK 01 MODE3/2352\nINDEX 01 00:00:00",
       }) {
    EXPECT_THAT(ParseCue(text), StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
  for (std::string_view rest : {
           "",
           "INDEX 00 00:00:00",
           "INDEX 01 00:00:75",
           "INDEX 01 00:60:00",
           "INDEX 01 00:00",
           "INDEX 01 0:-1:0",
           "INDEX 01 00:00:00 more",
           "INDEX 01 00:00:01\nINDEX 01 00:00:02",
           "INDEX 01 00:00:01\nINDEX 02 00:00:00",
           "INDEX 01 00:00:00\nSOMETHING else",
           "PREGAP 2\nINDEX 01 00:00:00",
           "PREGAP 00:02:00\nPREGAP 00:00:01\nINDEX 01 00:00:00",
           "INDEX 01 00:00:00\nTRACK 01 AUDIO\nINDEX 01 00:00:01",
           "INDEX 01 00:00:02\nTRACK 02 AUDIO\nINDEX 01 00:00:01",
       }) {
    EXPECT_THAT(ParseCue(absl::StrCat(kStart, rest)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << rest;
  }
}

TEST(ParseCueTest, AnErrorNamesTheLineButNotItsText) {
  EXPECT_THAT(ParseCue("FILE a BINARY\n\nSECRET\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       ::testing::AllOf(HasSubstr("line 3"),
                                        ::testing::Not(HasSubstr("SECRET")))));
}

TEST(ParseGdiTest, ReadsItsTracks) {
  ASSERT_OK_AND_ASSIGN(CdSheet sheet,
                       ParseGdi("3\r\n"
                                "1 0 4 2352 track01.bin 0\r\n"
                                " 2  600 0 2352 \"track 02.raw\" 0\r\n"
                                "3 45000 4 2048 track03.iso 0\r\n"));
  EXPECT_THAT(sheet.files, ElementsAre(CdSheet::File{.name = "track01.bin"},
                                       CdSheet::File{.name = "track 02.raw"},
                                       CdSheet::File{.name = "track03.iso"}));
  EXPECT_THAT(sheet.tracks,
              ElementsAre(Track{.number = 1,
                                .type = TrackType::kData,
                                .sector_bytes = 2352,
                                .address = 0,
                                .indexes = {{.number = 1, .file = 0}}},
                          Track{.number = 2,
                                .type = TrackType::kAudio,
                                .sector_bytes = 2352,
                                .address = 600,
                                .indexes = {{.number = 1, .file = 1}}},
                          Track{.number = 3,
                                .type = TrackType::kData,
                                .sector_bytes = 2048,
                                .address = 45000,
                                .indexes = {{.number = 1, .file = 2}}}));
}

TEST(ParseGdiTest, RefusesWhatItDoesNotUnderstand) {
  for (std::string_view text : {
           "",
           "0",
           "2\n1 0 4 2352 a 0",
           "1\n1 0 4 2352 a 0\n2 9 4 2352 b 0",
           "1\n1 0 4 2352 a",
           "1\n1 0 7 2352 a 0",
           "1\n1 0 4 1000 a 0",
           "1\n1 0 0 2048 a 0",
           "1\n1 0 4 2352 a 16",
           "1\n1 x 4 2352 a 0",
           "1\n1 4294967296 4 2352 a 0",
           "2\n2 0 4 2352 a 0\n1 9 4 2352 b 0",
       }) {
    EXPECT_THAT(ParseGdi(text), StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

constexpr std::string_view kCcd = R"([CloneCD]
Version=3
[Disc]
TocEntries=6
Sessions=1
[Session 1]
PreGapMode=1
[Entry 0]
Session=1
ADR=0x01
Point=0xa0
Control=0x04
PLBA=4350
[Entry 1]
Session=1
ADR=0x01
Point=0xa1
Control=0x00
PLBA=13350
[Entry 2]
Session=1
ADR=0x01
Point=0xa2
Control=0x00
PLBA=9000
[Entry 3]
Session=1
ADR=0x01
Point=0x01
Control=0x04
PLBA=0
[Entry 4]
Session=1
ADR=0x01
Point=0x02
Control=0x00
PLBA=600
[Entry 5]
Session=1
ADR=0x05
Point=0x01
Control=0x00
PLBA=77
)";

TEST(ParseCcdTest, ReadsTheTableOfContents) {
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCcd(kCcd, "disc.img"));
  EXPECT_THAT(sheet.files, ElementsAre(CdSheet::File{.name = "disc.img"}));
  EXPECT_THAT(sheet.tracks,
              ElementsAre(Track{.number = 1,
                                .type = TrackType::kData,
                                .sector_bytes = 2352,
                                .indexes = {{.number = 1, .sector = 0}}},
                          Track{.number = 2,
                                .type = TrackType::kAudio,
                                .sector_bytes = 2352,
                                .indexes = {{.number = 1, .sector = 600}}}));
}

TEST(ParseCcdTest, TakesTheModesAndGapsOfTheTrackSections) {
  std::string text = absl::StrReplaceAll(
      absl::StrCat(kCcd, "[CDText]\nEntries=1\nEntry 0=80 00 00 00\n",
                   "[TRACK 1]\nMODE=1\nINDEX 1=0\n"
                   "[TRACK 2]\nMODE=0\nINDEX 0=450\nINDEX 1=600\n"),
      {{"\n", "\r\n"}});
  ASSERT_OK_AND_ASSIGN(CdSheet sheet, ParseCcd(text, "disc.img"));
  ASSERT_THAT(sheet.tracks, SizeIs(2));
  EXPECT_EQ(sheet.tracks[0].type, TrackType::kMode1);
  EXPECT_EQ(sheet.tracks[1].type, TrackType::kAudio);
  EXPECT_THAT(sheet.tracks[1].indexes,
              ElementsAre(Index{.number = 0, .sector = 450},
                          Index{.number = 1, .sector = 600}));
}

TEST(ParseCcdTest, KnowsMode2) {
  ASSERT_OK_AND_ASSIGN(
      CdSheet sheet, ParseCcd(absl::StrCat(kCcd, "[TRACK 1]\nMODE=2\n"), "a"));
  ASSERT_THAT(sheet.tracks, SizeIs(2));
  EXPECT_EQ(sheet.tracks[0].type, TrackType::kMode2);
}

TEST(ParseCcdTest, RefusesAnIncompleteTableOfContents) {
  // The file ends early.
  EXPECT_THAT(ParseCcd(kCcd.substr(0, kCcd.find("[Entry 4]")), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Track 2 is missing, but not from the count.
  EXPECT_THAT(
      ParseCcd(absl::StrReplaceAll(kCcd, {{"Point=0x02", "Point=0x03"}}), "a"),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(ParseCcdTest, RefusesWhatItDoesNotUnderstand) {
  auto with = [](std::string_view from, std::string_view to) {
    return absl::StrReplaceAll(kCcd, {{from, to}});
  };
  EXPECT_THAT(ParseCcd("", "a"), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("[CloneCD]", "[Other]"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("PLBA=600", "PLBA=x"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("PLBA=600", ""), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("PLBA=600", "PLBA=-1"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("Point=0x02", "Point=0x01"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(with("PLBA=0\n", "PLBA=601\n"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(absl::StrCat(kCcd, "[Disc]\n"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseCcd(absl::StrCat("Version=3\n", kCcd), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Two places for the start of a track.
  EXPECT_THAT(
      ParseCcd(absl::StrCat(kCcd, "[TRACK 2]\nMODE=0\nINDEX 1=601\n"), "a"),
      StatusIs(absl::StatusCode::kInvalidArgument));
  // A data mode for a track that the table says is audio.
  EXPECT_THAT(ParseCcd(absl::StrCat(kCcd, "[TRACK 2]\nMODE=1\n"), "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view section :
       {"[TRACK 1]\nMODE=3\n", "[TRACK 1]\nMODE=1\nINDEX 100=0\n",
        "[TRACK 2]\nMODE=0\nINDEX 0=601\n", "[TRACK 3]\nMODE=0\n",
        "[TRACK 01]\nMODE=1\n"}) {
    EXPECT_THAT(ParseCcd(absl::StrCat(kCcd, section), "a"),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << section;
  }
  EXPECT_THAT(ParseCcd(with("Sessions=1", "Sessions=2"), "a"),
              StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(ReadCueFieldsTest, ReadsTheDiscsAndTheTracks) {
  EXPECT_THAT(ReadCueFields(R"(REM GENRE Imaginary
REM REPLAYGAIN_ALBUM_GAIN "-1.50 dB"
REM made by hand
REM COMMENT
PERFORMER "Various Inventions"
title "All the "Commands" at Once"
CATALOG 0000000000000
FILE "TITLE.bin" BINARY
  TRACK 01 AUDIO
    FLAGS DCP   PRE
    TITLE Without Quotes
    SONGWRITER ""
    INDEX 01 00:00:00
  TRACK 07 AUDIO
    TITLE "Not closed
    REM COMMENT "Of the track"
    ISRC XXXXX0100001
)"),
              ElementsAre(CueField{0, "GENRE", "Imaginary"},
                          CueField{0, "REPLAYGAIN_ALBUM_GAIN", "-1.50 dB"},
                          CueField{0, "PERFORMER", "Various Inventions"},
                          CueField{0, "TITLE", "All the \"Commands\" at Once"},
                          CueField{0, "CATALOG", "0000000000000"},
                          CueField{1, "FLAGS", "DCP   PRE"},
                          CueField{1, "TITLE", "Without Quotes"},
                          CueField{7, "TITLE", "\"Not closed"},
                          CueField{7, "COMMENT", "Of the track"},
                          CueField{7, "ISRC", "XXXXX0100001"}));
}

TEST(ReadCueFieldsTest, KeepsTheBytesOfAnotherEncoding) {
  EXPECT_THAT(ReadCueFields("TITLE \"\xC9t\xE9\"\r\n"),
              ElementsAre(CueField{0, "TITLE", "\xC9t\xE9"}));
  EXPECT_THAT(ReadCueFields(""), IsEmpty());
}

}  // namespace
}  // namespace refold
