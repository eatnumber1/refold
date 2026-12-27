// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Apart from measure_test, whose other blocks would leave their mark on this
// process's most memory.
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/measure.h"
#include "refold/memory_budget.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

constexpr uint64_t kKibi = 1024;

// A figure of this process in bytes, such as "VmRSS:".
absl::StatusOr<uint64_t> MemoryFigure(std::string_view name) {
  ASSIGN_OR_RETURN(std::string text,
                   bedrock::ReadFileToString("/proc/self/status"));
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    uint64_t kibibytes = 0;
    if (absl::ConsumePrefix(&line, name) && absl::ConsumeSuffix(&line, "kB") &&
        absl::SimpleAtoi(line, &kibibytes)) {
      return kibibytes * kKibi;
    }
  }
  return absl::NotFoundError(name);
}

TEST(MeasureBlockTest, KeepsLittleOfAFileThatDoesNotCompress) {
  ASSERT_OK_AND_ASSIGN(uint64_t before, MemoryFigure("VmRSS:"));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file, OpenTestFile("long.7z"));
  ASSERT_OK_AND_ASSIGN(Archive7z archive, ReadArchive7z(file));
  ASSERT_OK_AND_ASSIGN(Block block, archive.blocks[0]);
  MemoryBudget memory(uint64_t{1} << 30);
  bedrock::TerminationFlag stop;
  ASSERT_OK_AND_ASSIGN(
      BlockReport report,
      MeasureBlock(file, block,
                   {.spacings = {8 * 1024 * kKibi},
                    .spool = {.directory = ::testing::TempDir(), .limit = 0},
                    .memory = &memory,
                    .stop = &stop}));
  ASSERT_OK_AND_ASSIGN(uint64_t peak, MemoryFigure("VmHWM:"));
  EXPECT_EQ(report.spacings[0].index.checkpoints, 2);
  // The block is 24 MiB, packed too.
  EXPECT_LT(peak - before, 18 * 1024 * kKibi);
}

}  // namespace
}  // namespace refold
