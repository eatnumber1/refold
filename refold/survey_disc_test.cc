// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/survey_disc.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/hash.h"
#include "refold/measure.h"
#include "refold/member_scanner.h"
#include "refold/memory_budget.h"
#include "refold/survey.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::SizeIs;

struct Contents {
  std::string directory = "";
  std::string name;
  std::string bytes;
};

struct Surveyed {
  Json set;
  std::vector<Json> files;
};

struct Settings {
  uint64_t spool = uint64_t{1} << 30;
  bool stop = false;
  std::string spool_directory = ::testing::TempDir();
  std::vector<Json> known = {};
};

absl::StatusOr<Surveyed> Survey(const std::vector<Contents> &contents,
                                const Settings &settings = {}) {
  std::vector<bedrock::FileDescriptor> opened;
  for (const Contents &one : contents) {
    ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                     OpenBytes(one.bytes, ::testing::TempDir()));
    opened.push_back(std::move(file));
  }
  std::vector<SurveyedDiscFile> files;
  for (size_t i = 0; i < contents.size(); ++i) {
    files.push_back({.directory = contents[i].directory,
                     .name = contents[i].name,
                     .file = &opened[i]});
  }
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  if (settings.stop) stop.Set();
  MeasureOptions options = {
      .spacings = {100'000},
      .spool = {.directory = settings.spool_directory, .limit = settings.spool},
      .memory = &memory,
      .stop = &stop};
  Surveyed surveyed;
  ASSIGN_OR_RETURN(surveyed.set,
                   SurveyDisc(files, options,
                              {.find_block =
                                   [&](size_t block) {
                                     return block < settings.known.size()
                                                ? settings.known[block]
                                                : Json();
                                   },
                               .on_block =
                                   [&](size_t, const Json &record) {
                                     surveyed.files.push_back(record);
                                     return absl::OkStatus();
                                   }}));
  return surveyed;
}

// Files that make_disc made, by their names.
absl::StatusOr<std::vector<Contents>> Discs(
    const std::vector<std::string> &names) {
  std::vector<Contents> files;
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(std::string bytes, bedrock::ReadFileToString(absl::StrCat(
                                            "refold/testonly/discs/", name)));
    files.push_back({.name = name, .bytes = std::move(bytes)});
  }
  return files;
}

std::string Blake3Of(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return hash.Hex();
}

TEST(SurveyDiscTest, DescribesAGdiAndItsFiles) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"gd_2.raw", "gd.gdi", "gd_1.bin", "gd_3.bin",
                              "gd_4.raw", "gd_5.bin"}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  ASSERT_THAT(surveyed.set["sheets"], SizeIs(1));
  const Json &sheet = surveyed.set["sheets"][0];
  EXPECT_EQ(sheet["type"], "gdi");
  EXPECT_EQ(sheet["files"], 5);
  EXPECT_EQ(sheet["missing_files"], 0);
  EXPECT_EQ(sheet["tracks"], (Json{{"audio, 2352", 2}, {"data, 2352", 3}}))
      << sheet;
  EXPECT_FALSE(Has(surveyed.set, "retry"));
  ASSERT_THAT(surveyed.files, SizeIs(6));
  for (size_t i = 0; i < files.size(); ++i) {
    const Json &file = surveyed.files[i];
    EXPECT_EQ(file["loose_file"], files[i].name);
    EXPECT_EQ(file["size"], files[i].bytes.size());
    EXPECT_EQ(file["blake3"], Blake3Of(files[i].bytes));
    // The name of the audio does not say what it is, but the sheet does.
    EXPECT_EQ(file.contains("cd_image"), files[i].name != "gd.gdi") << file;
  }
  uint64_t sectors = files[0].bytes.size() / 2352;
  ASSERT_GT(sectors, 0);
  EXPECT_EQ(surveyed.files[0]["cd_image"]["audio_sectors"], sectors);
  EXPECT_EQ(surveyed.files[2]["cd_image"]["mode1"]["exact"],
            files[2].bytes.size() / 2352);
}

TEST(SurveyDiscTest, FindsTheSamplesOfAudioFiles) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<Contents> files,
      Discs({"waves.cue", "waves_1.iso", "waves_2.wav", "waves_3.wav"}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  EXPECT_EQ(surveyed.set["sheets"][0]["audio_files"], 2);
  ASSERT_THAT(surveyed.files, SizeIs(4));
  // Its sectors have 2048 bytes.
  EXPECT_FALSE(surveyed.files[1].contains("cd_image"));
  const Json &wave = surveyed.files[2];
  uint64_t offset = NumberIn(wave["samples"], "offset");
  uint64_t size = NumberIn(wave["samples"], "size");
  ASSERT_GT(offset, 0);
  ASSERT_LE(offset + size, files[2].bytes.size());
  const Json &audio = wave["cd_image"];
  EXPECT_EQ(audio["audio_sectors"], size / 2352) << wave;
  // They begin where the samples do.
  Contents samples = {
      .name = "a.bin",
      .bytes = files[2].bytes.substr(offset, size / 2352 * 2352)};
  ASSERT_OK_AND_ASSIGN(Surveyed alone, Survey({samples}));
  EXPECT_EQ(audio["flac_bytes"], alone.files[0]["cd_image"]["flac_bytes"]);
}

TEST(SurveyDiscTest, PacksSubchannelData) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"clone.ccd", "clone.img", "clone.sub"}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  const Json &sheet = surveyed.set["sheets"][0];
  EXPECT_EQ(sheet["subchannel_file"], true);
  EXPECT_EQ(sheet["missing_files"], 0);
  EXPECT_EQ(surveyed.files[1]["cd_image"]["sectors"], 221);
  uint64_t packed = NumberIn(surveyed.files[2]["subchannel"], "packed");
  EXPECT_GT(packed, 0);
  EXPECT_LT(packed, files[2].bytes.size());
  EXPECT_EQ(surveyed.files[2]["blake3"], Blake3Of(files[2].bytes));

  // It is hashed also if there is no room for it.
  ASSERT_OK_AND_ASSIGN(Surveyed no_room, Survey(files, {.spool = 1'000}));
  EXPECT_EQ(no_room.files[2]["subchannel"]["reason"], "too large to copy");
  EXPECT_EQ(no_room.files[2]["blake3"], Blake3Of(files[2].bytes));
}

TEST(SurveyDiscTest, ReadsTheImageOfASheetThatItDoesNotUnderstand) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"mixed.bin", "mixed.cue"}));
  files[1].bytes = "FILE nonsense";
  files.push_back({.name = "long.cue", .bytes = std::string(2'000'000, ' ')});
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  ASSERT_THAT(surveyed.set["sheets"], SizeIs(2));
  EXPECT_EQ(surveyed.set["sheets"][0]["reason"], "not understood");
  EXPECT_EQ(surveyed.set["sheets"][1]["reason"], "not understood");
  EXPECT_EQ(surveyed.files[0]["cd_image"]["sectors"],
            files[0].bytes.size() / 2352);
  EXPECT_TRUE(surveyed.set.contains("content_id"));
}

TEST(SurveyDiscTest, TheSheetSaysWhetherSectorsAreRaw) {
  // As long as whole raw sectors, too.
  Contents image = {.name = "a.bin", .bytes = std::string(2352 * 2048, 'x')};
  Contents sheet = {.name = "a.cue",
                    .bytes =
                        "FILE \"a.bin\" BINARY\n"
                        "  TRACK 01 MODE1/2048\n"
                        "    INDEX 01 00:00:00\n"};
  ASSERT_OK_AND_ASSIGN(Surveyed with, Survey({image, sheet}));
  EXPECT_FALSE(with.files[0].contains("cd_image")) << with.files[0];
  ASSERT_OK_AND_ASSIGN(Surveyed without, Survey({image}));
  EXPECT_TRUE(without.files[0].contains("cd_image"));
  EXPECT_THAT(without.set["sheets"], SizeIs(0));
}

TEST(SurveyDiscTest, CountsFilesThatAreNotThere) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"gd.gdi", "gd_1.bin"}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  EXPECT_EQ(surveyed.set["sheets"][0]["missing_files"], 4);
}

TEST(SurveyDiscTest, SaysThatNamesFitSeveralFiles) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"mixed.cue", "mixed.bin"}));
  files[1].name = "Mixed.bin";
  files.push_back({.name = "MIXED.bin", .bytes = files[1].bytes});
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey(files));
  EXPECT_EQ(surveyed.set["sheets"][0]["reason"],
            "names that fit several files");
}

TEST(SurveyDiscTest, CountsAnImageThatMayHaveSubchannelData) {
  ASSERT_OK_AND_ASSIGN(
      Surveyed surveyed,
      Survey({{.name = "a.img", .bytes = std::string(2448, 'x')}}));
  EXPECT_TRUE(Has(surveyed.files[0], "may_have_subchannels"));
}

TEST(SurveyDiscTest, GoesOnAfterTheFilesThatAreKnown) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files,
                       Discs({"clone.ccd", "clone.img", "clone.sub"}));
  ASSERT_OK_AND_ASSIGN(Surveyed whole, Survey(files));
  std::vector<Json> known = whole.files;
  known.pop_back();
  ASSERT_OK_AND_ASSIGN(Surveyed rest, Survey(files, {.known = known}));
  ASSERT_THAT(rest.files, SizeIs(1));
  EXPECT_EQ(rest.files[0], whole.files[2]);
  EXPECT_EQ(rest.set, whole.set);

  // A record of another file, or of another size, is not taken.
  known[0]["loose_file"] = "other.ccd";
  known[1]["size"] = 1;
  ASSERT_OK_AND_ASSIGN(Surveyed anew, Survey(files, {.known = known}));
  EXPECT_THAT(anew.files, SizeIs(3));
  EXPECT_EQ(anew.set, whole.set);
}

TEST(SurveyDiscTest, TriesAgainWhatCannotBeRead) {
  ASSERT_OK_AND_ASSIGN(
      bedrock::FileDescriptor write_only,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, ::testing::TempDir(),
                                O_TMPFILE | O_WRONLY, 0600));
  ASSERT_OK_AND_ASSIGN(size_t written,
                       bedrock::syscalls::write(
                           write_only, std::string(2352, 'x').data(), 2352));
  ASSERT_EQ(written, 2352);
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor good,
                       OpenBytes(std::string(2352, 'x'), ::testing::TempDir()));
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  MeasureOptions options = {
      .spacings = {100'000},
      .spool = {.directory = ::testing::TempDir(), .limit = 1'000'000},
      .memory = &memory,
      .stop = &stop};
  std::vector<Json> records;
  auto find_block = [](size_t) { return Json(); };
  auto on_block = [&](size_t, const Json &record) {
    records.push_back(record);
    return absl::OkStatus();
  };
  SurveyCallbacks callbacks = {.find_block = find_block, .on_block = on_block};

  // The sheet would say how to read the image.
  std::vector<SurveyedDiscFile> files = {
      {.directory = "", .name = "a.raw", .file = &good},
      {.directory = "", .name = "a.cue", .file = &write_only}};
  ASSERT_OK_AND_ASSIGN(Json set, SurveyDisc(files, options, callbacks));
  EXPECT_TRUE(Has(set, "retry"));
  EXPECT_EQ(set["sheets"][0]["reason"], "input or output");
  EXPECT_THAT(records, SizeIs(0));

  files = {{.directory = "", .name = "a.bin", .file = &write_only},
           {.directory = "", .name = "a.sub", .file = &write_only}};
  ASSERT_OK_AND_ASSIGN(set, SurveyDisc(files, options, callbacks));
  EXPECT_TRUE(Has(set, "retry"));
  EXPECT_FALSE(set.contains("content_id"));
  ASSERT_THAT(records, SizeIs(2));
  for (const Json &record : records) {
    EXPECT_EQ(record["reason"], "input or output") << record;
    EXPECT_TRUE(Has(record, "retry"));
  }
}

TEST(SurveyDiscTest, TriesAgainWhatCouldNotBePacked) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files, Discs({"clone.sub"}));
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed,
                       Survey(files, {.spool_directory = "/nowhere/at/all"}));
  EXPECT_EQ(surveyed.files[0]["subchannel"]["reason"], "input or output");
  EXPECT_TRUE(Has(surveyed.files[0], "retry"));
  EXPECT_TRUE(Has(surveyed.set, "retry"));
}

std::string Cue(std::string_view file, std::string_view kind,
                std::string_view track) {
  return absl::StrCat("FILE \"", file, "\" ", kind, "\n  TRACK 01 ", track,
                      "\n    INDEX 01 00:00:00\n");
}

TEST(SurveyDiscTest, ReadsWhatASheetCallsSomethingElse) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> discs,
                       Discs({"gd_1.bin", "gd_2.raw", "waves_2.wav"}));
  // Sectors that are said to be a WAVE file.
  ASSERT_OK_AND_ASSIGN(
      Surveyed audio,
      Survey({{.name = "a.bin", .bytes = discs[1].bytes},
              {.name = "a.cue", .bytes = Cue("a.bin", "WAVE", "AUDIO")}}));
  EXPECT_TRUE(audio.files[0].contains("cd_image")) << audio.files[0];
  // The reverse.
  ASSERT_OK_AND_ASSIGN(
      Surveyed wave,
      Survey({{.name = "a.wav", .bytes = discs[2].bytes},
              {.name = "a.cue", .bytes = Cue("a.wav", "BINARY", "AUDIO")}}));
  EXPECT_TRUE(wave.files[0].contains("samples")) << wave.files[0];
  // Raw sectors that are said to be of 2048 bytes.
  ASSERT_OK_AND_ASSIGN(
      Surveyed data, Survey({{.name = "a.raw", .bytes = discs[0].bytes},
                             {.name = "a.cue",
                              .bytes = Cue("a.raw", "BINARY", "MODE1/2048")}}));
  EXPECT_TRUE(data.files[0].contains("cd_image")) << data.files[0];
}

TEST(SurveyDiscTest, CountsSectorsWithSubchannelDataByTheSheet) {
  Contents image = {.name = "a.raw", .bytes = std::string(2448, 'x')};
  ASSERT_OK_AND_ASSIGN(
      Surveyed cdg,
      Survey(
          {image, {.name = "a.cue", .bytes = Cue("a.raw", "BINARY", "CDG")}}));
  EXPECT_TRUE(Has(cdg.files[0], "may_have_subchannels")) << cdg.files[0];
  // As long, but said to be something else.
  image.name = "a.bin";
  image.bytes = std::string(size_t{2448} * 128, 'x');
  ASSERT_OK_AND_ASSIGN(
      Surveyed other,
      Survey(
          {image,
           {.name = "a.cue", .bytes = Cue("a.bin", "BINARY", "MODE1/2048")}}));
  EXPECT_FALSE(Has(other.files[0], "may_have_subchannels"));
}

TEST(SurveyDiscTest, TakesTheFirstOfTwoSheets) {
  // Whole sectors of both lengths.
  Contents image = {.name = "a.bin", .bytes = std::string(2352 * 2048, 'x')};
  Contents raw = {.name = "1.cue",
                  .bytes = Cue("a.bin", "BINARY", "MODE1/2352")};
  Contents other = {.name = "2.cue",
                    .bytes = Cue("a.bin", "BINARY", "MODE1/2048")};
  ASSERT_OK_AND_ASSIGN(Surveyed first, Survey({raw, other, image}));
  EXPECT_THAT(first.set["sheets"], SizeIs(2));
  EXPECT_TRUE(first.files[2].contains("cd_image"));
  ASSERT_OK_AND_ASSIGN(Surveyed second, Survey({other, raw, image}));
  EXPECT_FALSE(second.files[2].contains("cd_image"));
}

TEST(SurveyDiscTest, TracksOfSeveralSectorSizesAreNotRaw) {
  Contents image = {.name = "a.bin", .bytes = std::string(2352 * 2048, 'x')};
  for (auto [one, two] :
       {std::pair("2352", "2048"), std::pair("2048", "2352")}) {
    Contents sheet = {
        .name = "a.cue",
        .bytes = absl::StrCat(
            Cue("a.bin", "BINARY", absl::StrCat("MODE1/", one)),
            "  TRACK 02 MODE1/", two, "\n    INDEX 01 00:01:00\n")};
    ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({image, sheet}));
    ASSERT_FALSE(Has(surveyed.set["sheets"][0], "reason")) << surveyed.set;
    EXPECT_FALSE(surveyed.files[0].contains("cd_image"));
  }
}

TEST(SurveyDiscTest, PrefersTheFilesInTheSheetsDirectory) {
  Contents wanted = {.directory = "x/",
                     .name = "a.bin",
                     .bytes = std::string(2352 * 2048, 'x')};
  Contents same_name = {
      .directory = "b/", .name = "a.bin", .bytes = std::string(2352, 'x')};
  Contents sheet = {.directory = "x/",
                    .name = "a.cue",
                    .bytes = Cue("a.bin", "BINARY", "MODE1/2048")};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({same_name, sheet, wanted}));
  EXPECT_TRUE(surveyed.files[0].contains("cd_image"));
  EXPECT_FALSE(surveyed.files[2].contains("cd_image"));
  // Also if its name is written in another way.
  wanted.name = "A.BIN";
  ASSERT_OK_AND_ASSIGN(Surveyed upper, Survey({same_name, sheet, wanted}));
  EXPECT_TRUE(upper.files[0].contains("cd_image"));
  EXPECT_FALSE(upper.files[2].contains("cd_image"));
  wanted.name = "a.bin";
  // Neither is nearer.
  sheet.directory = "c/";
  ASSERT_OK_AND_ASSIGN(Surveyed unclear, Survey({same_name, sheet, wanted}));
  EXPECT_EQ(unclear.set["sheets"][0]["reason"], "names that fit several files");
}

TEST(SurveyDiscTest, DescribesSessionsAndGaps) {
  Contents sheet = {.name = "a.cue",
                    .bytes =
                        "REM SESSION 01\n"
                        "FILE \"a.bin\" BINARY\n"
                        "  TRACK 01 AUDIO\n"
                        "    PREGAP 00:02:00\n"
                        "    INDEX 01 00:00:00\n"
                        "    POSTGAP 00:00:03\n"
                        "REM SESSION 02\n"
                        "  TRACK 02 MODE1/2352\n"
                        "    INDEX 01 00:01:00\n"};
  ASSERT_OK_AND_ASSIGN(Surveyed surveyed, Survey({sheet}));
  const Json &record = surveyed.set["sheets"][0];
  EXPECT_EQ(record["sessions"], 2) << record;
  EXPECT_EQ(record["gap_sectors"], 153);
}

TEST(SurveyDiscTest, KnowsTheFilesOfADiscByTheirNames) {
  for (std::string_view name :
       {"a.cue", "a.GDI", "a.ccd", "a.bin", "a.Img", "a.iso"}) {
    EXPECT_TRUE(IsNamedLikeDiscFile(name)) << name;
  }
  for (std::string_view name : {"a.rar", "a.r00", "a.sub", "a.wav", "cue"}) {
    EXPECT_FALSE(IsNamedLikeDiscFile(name)) << name;
  }
}

TEST(SurveyDiscTest, StopsAtASignal) {
  ASSERT_OK_AND_ASSIGN(std::vector<Contents> files, Discs({"mixed.bin"}));
  EXPECT_THAT(Survey(files, {.stop = true}).status(),
              StatusIs(absl::StatusCode::kCancelled));
}

}  // namespace
}  // namespace refold
