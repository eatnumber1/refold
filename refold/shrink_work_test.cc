// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That storing something takes no more work than its choices need. The work is
// counted, and not timed. No proof was tried: a prover would have to go through
// each step of liblzma, or of the model of sound, for a mebibyte of data.
#include <fcntl.h>
#include <sched.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/h264_fast_model.h"
#include "refold/h264_headers.h"
#include "refold/sound_matches.h"
#include "refold/sound_model.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/work_meter.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

using ::testing::Lt;

// The steps that packing so many bytes takes, as one block.
absl::StatusOr<uint64_t> StepsToPack(size_t size) {
  // Text, for which one way is clearly the best.
  std::mt19937 random(1);
  std::string content;
  while (content.size() < size) absl::StrAppend(&content, random() % 5000, " ");
  content.resize(size);
  uint64_t group = size;
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  StartWork();
  RETURN_IF_ERROR(
      WriteXzBlocks(*InMemory(content), std::span(&group, 1), out).status());
  return WorkSoFar().steps;
}

TEST(ShrinkWorkTest, ALongBlockIsNotPackedInEachWay) {
  // The meter loses steps of threads that run side by side.
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> set{};
  auto here = static_cast<size_t>(sched_getcpu());
  set.at(here / 64) = uint64_t{1} << here % 64;
  auto one = std::bit_cast<cpu_set_t>(set);
  ASSERT_EQ(sched_setaffinity(0, sizeof(one), &one), 0);
  constexpr size_t kShort = size_t{1} << 20;
  constexpr size_t kTimes = 6;
  // In each of the three ways.
  ASSERT_OK_AND_ASSIGN(uint64_t short_steps, StepsToPack(kShort));
  ASSERT_OK_AND_ASSIGN(uint64_t long_steps, StepsToPack(kTimes * kShort));
  EXPECT_THAT(long_steps, Lt(kTimes * short_steps * 6 / 10));
}

// A chunk has room for hundreds of thousands of small slices, and whoever reads
// it does the same work before each.
TEST(ShrinkWorkTest, AVideoMayChangeItsSizeWithEachSlice) {
  FastWriter coder;
  FastContexts rare(coder, H264FastModel<FastWriter>::kKinds);
  H264FastModel model(coder, rare);
  H264ParameterSets::Slice wide;
  wide.sequence.width = 256;
  wide.sequence.height = 144;
  H264ParameterSets::Slice high;
  high.sequence.width = 144;
  high.sequence.height = 256;
  // Memory is made for the first ones.
  model.Begin(wide);
  model.Begin(high);
  StartWork();
  for (int i = 0; i < 500; ++i) {
    model.Begin(wide);
    model.Begin(high);
  }
  Work work = WorkSoFar();
  // Less than one for each macroblock of ten slices.
  EXPECT_THAT(work.steps + work.copied, Lt(10U * 256U * 144U));
}

TEST(ShrinkWorkTest, SettingsForSoundAreChosenFromSomeOfIt) {
  constexpr size_t kChannels = 2;
  std::vector<int16_t> samples =
      MakeSound({.channels = kChannels, .frames = size_t{1} << 18});
  StartWork();
  ASSERT_OK_AND_ASSIGN(auto errors, SoundErrors({}, kChannels, samples));
  uint64_t once = WorkSoFar().steps;
  StartWork();
  ASSERT_OK_AND_ASSIGN(SoundSettings settings, FitSound(kChannels, samples));
  EXPECT_THAT(WorkSoFar().steps, Lt(4 * once));
}

}  // namespace
}  // namespace refold
