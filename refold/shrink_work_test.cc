// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That storing something takes no more work than its choices need. The work is
// counted, and not timed. No proof was tried: a prover would have to go through
// each step of liblzma, or of the models of sound and pictures.
#include <fcntl.h>
#include <lzma.h>
#include <sched.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/exact_float.h"
#include "refold/fast_coder.h"
#include "refold/fast_contexts.h"
#include "refold/h264_fast_model.h"
#include "refold/h264_headers.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_quick_model.h"
#include "refold/sound_matches.h"
#include "refold/sound_model.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/work_meter.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

using ::testing::Lt;

// Any numbers will do, but the same each time.
class Numbers {
 public:
  // The next one, below 2 to the power of `bits`.
  uint32_t Next(unsigned bits) {
    // A linear congruential generator, with the numbers of Knuth's MMIX. Its
    // highest bits are the best.
    constexpr uint64_t kFactor = 6364136223846793005;
    constexpr uint64_t kStep = 1442695040888963407;
    constexpr unsigned kStateBits = 64;
    state_ = (state_ * kFactor) + kStep;
    return static_cast<uint32_t>(state_ >> (kStateBits - bits));
  }

 private:
  uint64_t state_ = 1;
};

// Units of 64 bytes, each of which comes again many times. What a byte is like
// hangs on where in its 8 it is, so one way of packing is clearly the best.
std::string Units(size_t size) {
  // So that units come again, but not next to each other.
  constexpr unsigned kUnitsBits = 11;
  constexpr size_t kUnitBytes = 64;
  constexpr size_t kFrame = 8;
  // Random are the four highest bits of a byte.
  constexpr unsigned kRandomBits = 4;
  Numbers numbers;
  std::vector<std::string> units(size_t{1} << kUnitsBits,
                                 std::string(kUnitBytes, '\0'));
  for (std::string &unit : units) {
    for (size_t i = 0; i < unit.size(); ++i) {
      unit[i] = static_cast<char>((numbers.Next(kRandomBits) << kRandomBits) +
                                  (i % kFrame));
    }
  }
  std::string content;
  while (content.size() < size) content += units[numbers.Next(kUnitsBits)];
  content.resize(size);
  return content;
}

// The steps of packing it as one block.
absl::StatusOr<uint64_t> StepsToPack(std::string_view content) {
  uint64_t group = content.size();
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  StartWork();
  RETURN_IF_ERROR(
      WriteXzBlocks(*computing, *InMemory(content), std::span(&group, 1), out)
          .status());
  return WorkSoFar().steps;
}

// Those of liblzma's strongest settings, once.
absl::StatusOr<uint64_t> StepsToPackOnce(const std::string &content) {
  std::vector<uint8_t> packed(lzma_stream_buffer_bound(content.size()));
  size_t size = 0;
  StartWork();
  constexpr uint32_t kStrongest = 9 | LZMA_PRESET_EXTREME;
  std::span<const uint8_t> bytes = bedrock::BlobOf(content);
  lzma_ret result = lzma_easy_buffer_encode(
      kStrongest, LZMA_CHECK_CRC64, nullptr, bytes.data(), bytes.size(),
      packed.data(), &size, packed.size());
  if (result != LZMA_OK) {
    return bedrock::InternalErrorBuilder() << "liblzma failed: " << result;
  }
  return WorkSoFar().steps;
}

// All but the shortest blocks are only tried on a sample.
TEST(ShrinkWorkTest, ABlockIsPackedWithTheStrongestSettingsOnce) {
  // The meter loses steps of threads that run side by side.
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> set{};
  auto here = static_cast<size_t>(sched_getcpu());
  set.at(here / 64) = uint64_t{1} << here % 64;
  auto one = std::bit_cast<cpu_set_t>(set);
  ASSERT_EQ(sched_setaffinity(0, sizeof(one), &one), 0);
  struct Case {
    size_t size;
    // Of packing it once. Trying all three ways takes three.
    double most;
  };
  for (auto [size, most] : {Case{.size = size_t{1} << 20, .most = 2.2},
                            Case{.size = size_t{6} << 20, .most = 1.6}}) {
    SCOPED_TRACE(size);
    std::string content = Units(size);
    ASSERT_OK_AND_ASSIGN(uint64_t once, StepsToPackOnce(content));
    ASSERT_OK_AND_ASSIGN(uint64_t steps, StepsToPack(content));
    EXPECT_THAT(static_cast<double>(steps),
                Lt(static_cast<double>(once) * most));
  }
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

// The steps that a grey picture takes whose blocks are all this one.
template <class Model>
uint64_t StepsToCode(const JpegBlock &block) {
  constexpr uint16_t kQuantizer = 8;
  constexpr uint32_t kBlocksAcross = 64;
  constexpr uint32_t kRows = 16;
  constexpr uint32_t kTableBits = 12;
  constexpr uint64_t kEnough = uint64_t{1} << 20;
  JpegComponent component = {.across = 1, .down = 1};
  component.quantizers.fill(kQuantizer);
  JpegLayout layout = {.mcus_across = kBlocksAcross,
                       .mcu_rows = kRows,
                       .components = {component}};
  uint64_t numbers_left = kEnough;
  StartWork();
  Model model(layout, kTableBits);
  for (uint32_t i = 0; i < layout.mcu_rows; ++i) {
    JpegMcuRow row(layout);
    for (JpegBlock &each : row.blocks[0]) each = block;
    EXPECT_TRUE(model.Code(row, numbers_left));
  }
  model.Finish();
  return WorkSoFar().steps;
}

template <class Model>
class JpegWorkTest : public testing::Test {};
using JpegModels =
    testing::Types<JpegModel<ExactFloat>, JpegQuickModel<ExactFloat>>;
TYPED_TEST_SUITE(JpegWorkTest, JpegModels);

// The last number of a block that is not 0 is the last that takes work, also
// where that is none.
TYPED_TEST(JpegWorkTest, BlocksOfZerosTakeLittle) {
  JpegBlock full = {};
  full.back() = 1;
  EXPECT_THAT(10 * StepsToCode<TypeParam>({}),
              Lt(StepsToCode<TypeParam>(full)));
}

}  // namespace
}  // namespace refold
