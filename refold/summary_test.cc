// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/summary.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/survey.h"

namespace refold {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

constexpr uint64_t kMebi = uint64_t{1} << 20;

Json Block(const std::string &method, uint64_t unpacked) {
  return {{"method", method},
          {"packed", kMebi},
          {"unpacked", unpacked},
          {"checked", unpacked},
          {"decoder_memory", kMebi / 2},
          {"decode_cpu_seconds", 2.0},
          {"decode_wall_seconds", 3.0}};
}

TEST(SummaryTest, AddsUpTheBlocksOfEachMethod) {
  Summary summary(std::vector<uint64_t>{kMebi, 100});
  summary.AddArchive({{"files", 7}, {"solid", true}});
  Json block = Block("LZMA2", 4 * kMebi);
  block["dictionary_resets"] = 1;
  block["state_resets"] = 2;
  block["longest_run"] = 2 * kMebi;
  block["coders"] = {{{"method", "LZMA2"},
                      {"dictionary", 8 * kMebi},
                      {"unpacked", 4 * kMebi}}};
  block["spacings"] = {{{"spacing", kMebi},
                        {"checkpoints", 3},
                        {"full_window_bytes", 3 * kMebi},
                        {"ranges", 10},
                        {"index_bytes", kMebi / 2},
                        {"largest_checkpoint_bytes", kMebi / 4},
                        {"zstd_checkpoints", 3},
                        {"zstd_from_bytes", 400},
                        {"zstd_bytes", 100},
                        {"movable_checkpoints", 1},
                        {"moved_index_bytes", kMebi / 4},
                        {"typical_segment_cpu_seconds", 0.25},
                        {"worst_segment_cpu_seconds", 0.5}}};
  summary.AddBlock(block);
  block["spacings"][0]["typical_segment_cpu_seconds"] = 0.75;
  summary.AddBlock(block);
  summary.AddBlock(Block("PPMD", kMebi / 2));
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 archives, 3 blocks measured, 3.0 MiB packed, "
                              "8.5 MiB unpacked"));
  EXPECT_THAT(text, HasSubstr("| solid archives | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| files and directories | 7 |\n"));
  EXPECT_THAT(
      text,
      HasSubstr("| LZMA2 | 2 | 2.0 | 8.0 | 4.0 | 0.5 | 4.0 | 6.0 | 2 |\n"));
  EXPECT_THAT(text, HasSubstr("| LZMA2, dictionary 8 MiB | 2 | 8.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| 1 MiB | 1 | 33.33% | 5.88% |\n"));
  EXPECT_THAT(text, HasSubstr("| 100 B | 0 | 0.00% | 0.00% |\n"));
  EXPECT_THAT(text, HasSubstr("| 1 MiB | LZMA2 | 2 | 6 | 6.0 | 20 | 1.0 | "
                              "12.50% | 0.2 | 25.00% | 6 | 2 | 6.25% |\n"));
  EXPECT_THAT(text, HasSubstr("| 1 MiB | LZMA2 | 0.500 | 0.500 |\n"));
  EXPECT_THAT(text, HasSubstr("| LZMA2 | 2 | 4 | 2.0 |\n"));
  EXPECT_THAT(text, Not(HasSubstr("inside them")));
  EXPECT_TRUE(summary.is_complete());
}

TEST(SummaryTest, SaysWhatWasNotMeasuredWithoutNames) {
  Summary summary(std::vector<uint64_t>{1024});
  summary.AddArchive(
      {{"reason", "input or output"}, {"detail", "NOT_FOUND: /secret"}});
  summary.AddArchive(Json());
  summary.AddBlock({{"reason", "unsupported"}, {"method", "BZip2"}});
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| input or output | 1 | 0 |\n"));
  EXPECT_THAT(text, HasSubstr("| unsupported (BZip2) | 0 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("1 of the archives are not finished"));
  EXPECT_THAT(text, Not(HasSubstr("secret")));
  // Nothing was unpacked, which no share can be of.
  EXPECT_THAT(text, HasSubstr("| 1 KiB | 0 | - | - |\n"));
  EXPECT_FALSE(summary.is_complete());
}

TEST(SummaryTest, AddsUpTheMembersOfZipArchives) {
  Summary summary(std::vector<uint64_t>{kMebi});
  summary.AddArchive({{"format", "zip"},
                      {"zip64", true},
                      {"mark", "TorrentZip"},
                      {"comment_bytes", 22}});
  Json one = Block("Deflate", 4 * kMebi);
  one["zip"] = {{"extra_fields", {1, 0x5455}}, {"local_header_matches", true}};
  one["zlib"] = {{"settings", {{{"level", 9}, {"memory", 8}}}},
                 {"complete", false}};
  Json other = Block("Deflate", kMebi);
  other["packed"] = 3 * kMebi;
  other["zip"] = {{"extra_fields", {0x5455}}, {"local_header_matches", false}};
  other["zlib"] = {{"settings", Json::array()}, {"complete", true}};
  Json encrypted = {{"method", "Deflate"}, {"reason", "encrypted"}};
  summary.AddBlock({{"streams", {one, other, encrypted}}});
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 archives, 2 blocks measured"));
  EXPECT_THAT(text, HasSubstr("| encrypted (Deflate) | 0 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| with zip64 records | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| with a comment | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| members whose two headers differ | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| TorrentZip | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| 0x0001 | 1 |\n| 0x5455 | 2 |\n"));
  EXPECT_THAT(text, HasSubstr("| all streams | 2 | 100.00% | 4.0 | 100.00% |\n"
                              "| any | 1 | 50.00% | 1.0 | 25.00% |\n"
                              "| level 9, memLevel 8 | 1 | 50.00% | 1.0 | "
                              "25.00% |\n\n1 of the streams"));
  // What a group as a whole lacks.
  summary.AddBlock({{"streams", Json::array()},
                    {"unmeasured_blocks", 7},
                    {"reason", "input or output"}});
  text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| too many blocks inside | 0 | 7 |\n"));
  EXPECT_THAT(text, HasSubstr("| input or output | 0 | 1 |\n"));
}

TEST(SummaryTest, CountsMembersAndTheArchivesAmongThem) {
  Summary summary(std::vector<uint64_t>{kMebi});
  summary.AddArchive({{"files", 2}});
  Json block = Block("Copy", 2 * kMebi);
  block["members"] = {
      {{"size", kMebi}, {"kind", "text"}, {"type", "text"}},
      {{"size", kMebi - 1},
       {"kind", "archive"},
       {"type", "7z"},
       {"archive",
        {{"files", 1},
         {"block_records", Json::array({Block("PPMD", kMebi)})}}}}};
  summary.AddBlock(block);
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| 1 MiB | 1 | 1.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| 4 MiB | 1 | 1.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| archive | 7z | 1 | 1.0 |\n"));
  size_t nested = text.find("# Archives inside them");
  ASSERT_NE(nested, std::string::npos);
  EXPECT_THAT(text.substr(0, nested), Not(HasSubstr("| PPMD |")));
  EXPECT_THAT(text.substr(nested), HasSubstr("| PPMD | 1 |"));
  EXPECT_TRUE(summary.is_complete());
}

TEST(SummaryTest, CountsTheMembersThatHaveNoRecordOfTheirOwn) {
  Summary summary(std::vector<uint64_t>{kMebi});
  Json block = Block("Copy", 2 * kMebi);
  block["more_members"] = {{{"type", "zip"},
                            {"kind", "archive"},
                            {"size_bits", 11},
                            {"members", 5},
                            {"bytes", 2 * kMebi}}};
  summary.AddBlock(block);
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| archive | zip | 5 | 2.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| 4 KiB | 5 | 2.0 |\n"));
}

TEST(SummaryTest, AddsUpRarArchives) {
  Summary summary(std::vector<uint64_t>{kMebi});
  Json archive = {{"format", "rar"},
                  {"version", 5},
                  {"volumes", 3},
                  {"recovery_record", true},
                  {"blocks", 1}};
  archive["volume_sets"] = {{{"format", "rar"}, {"locked", true}}};
  summary.AddArchive(archive);
  Json block = Block("RAR 5", kMebi);
  block["bytes_after_end"] = 9;
  block["members"] = {{{"size", 1}}};
  block["member_count"] = 1;
  block["reason"] = "damaged";
  block["failed_members"] = {{"encrypted", 2}, {"not reached", 4}};
  block["coders"] = {{{"method", "RAR 5 method 3"},
                      {"dictionary", 32 * kMebi},
                      {"members", 7},
                      {"unpacked", kMebi}}};
  // As a record of the volumes that lay in the block.
  Json inside = Block("RAR 4", 2 * kMebi);
  block["volume_sets"] = {{{"format", "rar"},
                           {"version", 4},
                           {"volumes", 2},
                           {"block_records", {inside}}}};
  summary.AddBlock(block);
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 archives, 1 blocks measured, "));
  EXPECT_THAT(text, HasSubstr("| damaged (RAR 5) | 0 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| members: encrypted (RAR 5) | 0 | 2 |\n"));
  EXPECT_THAT(text, HasSubstr("| members: not reached (RAR 5) | 0 | 4 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| RAR 5 method 3, dictionary 32 MiB | 7 | 1.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| of RAR 5 or later | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| locked | 1 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| bytes after the end of a tar archive | 0 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| volumes of all archives | 3 |\n"));
  EXPECT_THAT(text, HasSubstr("| volumes of all archives | 2 |\n"));
  EXPECT_THAT(text, HasSubstr("| with a recovery record | 1 |\n"));
  EXPECT_FALSE(summary.is_complete());
}

TEST(SummaryTest, CountsTheBlocksInsideThatWereTooMany) {
  Summary summary(std::vector<uint64_t>{kMebi});
  Json block = Block("Copy", kMebi);
  block["members"] = {{{"size", 1}, {"archive", {{"unmeasured_blocks", 7}}}}};
  summary.AddBlock(block);
  EXPECT_THAT(summary.Markdown(),
              HasSubstr("| too many blocks inside | 0 | 7 |\n"));
  EXPECT_FALSE(summary.is_complete());
}

TEST(SummaryTest, SaysThatNotAllMembersWereLookedInto) {
  Summary summary(std::vector<uint64_t>{kMebi});
  Json block = Block("Copy", kMebi);
  block["unopened_members"] = 3;
  summary.AddBlock(block);
  EXPECT_THAT(
      summary.Markdown(),
      HasSubstr("| too many archives and CD images inside | 0 | 1 |\n"));
  EXPECT_FALSE(summary.is_complete());
}

TEST(SummaryTest, AddsUpTheImagesOfCds) {
  Summary summary(std::vector<uint64_t>{kMebi});
  Json block = Block("Copy", 2 * kMebi);
  Json image = {{"stride", 2448},     {"sectors", 10},
                {"audio_sectors", 4}, {"silent_sectors", 1},
                {"flac_bytes", 2352}, {"mode1", {{"sectors", 5}, {"exact", 4}}},
                {"form2_sectors", 1}, {"form2_zero_edc", 1}};
  block["members"] = {{{"size", 1}, {"cd_image", image}},
                      {{"size", 1}, {"cd_image", {{"reason", "memory"}}}},
                      {{"size", 1}, {"may_have_subchannels", true}}};
  summary.AddBlock(block);
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| raw images | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| of audio alone | 0 |\n"));
  EXPECT_THAT(text, HasSubstr("| with subchannel data | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| not scanned for a failure | 1 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| maybe with subchannel data, not scanned | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| silent audio sectors | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| audio as FLAC, of before | 25.00% |\n"));
  EXPECT_THAT(text, HasSubstr("| mode 1 | 5 | 4 | 80.00% |\n"));
  EXPECT_THAT(text, HasSubstr("| mode 2 form 2 | 1 | 1 | 100.00% |\n"));
  // For the one whose scan failed.
  EXPECT_FALSE(summary.is_complete());
}

TEST(SummaryTest, KeepsLooseCdImagesApart) {
  Summary summary(std::vector<uint64_t>{kMebi});
  summary.AddArchive(
      {{"format", "loose CD image"},
       {"sheets",
        {{{"type", "cue"},
          {"missing_files", 1},
          {"sessions", 2},
          {"tracks", {{"audio, 2352", 3}}}},
         {{"type", "ccd"},
          {"missing_files", 0},
          {"subchannel_file", true},
          {"tracks", {{"audio, 2352", 1}, {"mode 1, 2352", 1}}}}}}});
  summary.AddBlock({{"loose_file", "secret.bin"},
                    {"size", 2 * kMebi},
                    {"type", "unknown"},
                    {"kind", "other"},
                    {"may_have_subchannels", true}});
  summary.AddBlock({{"loose_file", "secret.wav"},
                    {"size", kMebi},
                    {"type", "wav"},
                    {"kind", "audio"},
                    {"samples", {{"offset", 44}, {"size", 4'704}}},
                    {"cd_image", {{"sectors", 2}, {"audio_sectors", 2}}}});
  summary.AddBlock({{"loose_file", "secret.sub"},
                    {"size", kMebi},
                    {"type", "unknown"},
                    {"kind", "other"},
                    {"subchannel", {{"packed", kMebi / 4}}}});
  EXPECT_TRUE(summary.is_complete());
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 sets of files, 3 files, 4.0 MiB."));
  EXPECT_THAT(text, HasSubstr("| .ccd | 1 |\n| .cue | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| sets without one | 0 |\n"));
  EXPECT_THAT(text, HasSubstr("| that name a file that was not given | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| of several sessions | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| with a subchannel file | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| audio, 2352 | 4 |\n| mode 1, 2352 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| audio | wav | 1 | 1.0 |\n"));
  EXPECT_THAT(text, HasSubstr("| other | unknown | 2 | 3.0 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| audio files with the samples of a CD | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("of before | 25.00% |\n"));
  EXPECT_THAT(text, HasSubstr("| raw images | 1 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| maybe with subchannel data, not scanned | 1 |\n"));
  EXPECT_THAT(text, Not(HasSubstr("secret")));
  EXPECT_THAT(text, Not(HasSubstr("# Survey of archives")));

  summary.AddArchive(
      {{"format", "loose CD image"},
       {"sheets", {{{"type", "gdi"}, {"reason", "not understood"}}}}});
  summary.AddArchive({{"format", "loose CD image"}, {"sheets", Json::array()}});
  // One of whose files could not be opened.
  summary.AddArchive(
      {{"format", "loose CD image"}, {"reason", "input or output"}});
  summary.AddBlock({{"loose_file", "a"}, {"reason", "input or output"}});
  summary.AddBlock({{"loose_file", "a.sub"},
                    {"subchannel", {{"reason", "too large to copy"}}}});
  // Archives have their own part.
  summary.AddBlock(Block("PPMD", kMebi));
  summary.AddArchive({{"files", 7}});
  EXPECT_FALSE(summary.is_complete());
  text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("| not understood | 1 | 0 |\n"));
  EXPECT_THAT(text, HasSubstr("| input or output | 0 | 2 |\n"));
  EXPECT_THAT(text,
              HasSubstr("| subchannel data: too large to copy | 0 | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("| sets without one | 1 |\n"));
  EXPECT_THAT(text, HasSubstr("1 archives, 1 blocks measured, 1.0 MiB"));
}

TEST(SummaryTest, KnowsAnUnfinishedLooseCdImageByItsFiles) {
  Summary summary(std::vector<uint64_t>{kMebi});
  summary.AddArchive(Json());
  summary.AddBlock({{"loose_file", "a"}, {"size", 1}});
  summary.AddBlock({{"loose_file", "b"}, {"size", 1}});
  EXPECT_FALSE(summary.is_complete());
  std::string text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 sets of files, 2 files"));
  EXPECT_THAT(text, HasSubstr("1 of the sets are not finished"));
  EXPECT_THAT(text, Not(HasSubstr("# Survey of archives")));
  // An archive that is not finished stays one.
  summary.AddArchive(Json());
  summary.AddBlock(Block("PPMD", kMebi));
  text = summary.Markdown();
  EXPECT_THAT(text, HasSubstr("1 archives, 1 blocks measured"));
  EXPECT_THAT(text, HasSubstr("1 of the archives are not finished"));
}

TEST(SizeTextTest, UsesTheLargestUnitThatFits) {
  EXPECT_EQ(SizeText(0), "0 B");
  EXPECT_EQ(SizeText(1000), "1000 B");
  EXPECT_EQ(SizeText(3 << 10), "3 KiB");
  EXPECT_EQ(SizeText(5 << 20), "5 MiB");
  EXPECT_EQ(SizeText(uint64_t{2} << 30), "2 GiB");
}

}  // namespace
}  // namespace refold
