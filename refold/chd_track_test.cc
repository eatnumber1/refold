// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chd_track.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sheet.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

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
       }) {
    EXPECT_THAT(ParseChdTrack(1, text), StatusIs(absl::StatusCode::kDataLoss))
        << text;
  }
  EXPECT_THAT(ParseChdTrack(1, "TRACK:1 TYPE:AUDIO SUBTYPE:RW FRAMES:9"),
              StatusIs(absl::StatusCode::kUnimplemented));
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

}  // namespace
}  // namespace refold
