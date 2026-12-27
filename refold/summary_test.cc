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
  size_t nested = text.find("# 7z archives inside them");
  ASSERT_NE(nested, std::string::npos);
  EXPECT_THAT(text.substr(0, nested), Not(HasSubstr("| PPMD |")));
  EXPECT_THAT(text.substr(nested), HasSubstr("| PPMD | 1 |"));
  EXPECT_TRUE(summary.is_complete());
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
