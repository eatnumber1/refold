// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checkpoints.h"

#include <fcntl.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_7z.h"
#include "refold/block_decoder.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/test_archives.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::SizeIs;

// Counts the bytes that are read of `bytes`.
class CountedBytes : public Bytes {
 public:
  explicit CountedBytes(std::shared_ptr<const Bytes> bytes)
      : bytes_(std::move(bytes)) {}

  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    count_ += out.size();
    return bytes_->ReadAt(offset, out);
  }
  uint64_t TakeCount() const { return count_.exchange(0); }

 private:
  std::shared_ptr<const Bytes> bytes_;
  mutable std::atomic<uint64_t> count_ = 0;
};

struct TestBlock {
  std::shared_ptr<const CountedBytes> archive;
  Block block;
  std::string truth;

  absl::StatusOr<std::unique_ptr<ByteSource>> Open() const {
    return OpenBlock(*archive, block, Checkpoints::kYes);
  }
  uint64_t size() const { return truth.size(); }
};

absl::StatusOr<std::string> ReadText(ByteSource &source, uint64_t size) {
  std::vector<uint8_t> bytes(size);
  ASSIGN_OR_RETURN(size_t count, ReadUpTo(source, bytes));
  return std::string(bytes.begin(),
                     bytes.begin() + static_cast<ptrdiff_t>(count));
}

absl::StatusOr<TestBlock> ReadTestBlock(std::string_view name) {
  ASSIGN_OR_RETURN(
      std::shared_ptr<const Bytes> file,
      OpenFile(bedrock::DirFd::kCwd, TestFilePath(absl::StrCat(name, ".7z"))));
  TestBlock made;
  made.archive = std::make_shared<CountedBytes>(std::move(file));
  ASSIGN_OR_RETURN(Archive7z archive, ReadArchive7z(*made.archive));
  ASSIGN_OR_RETURN(made.block, archive.blocks[0]);
  // By the decoders without checkpoints.
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source,
                   OpenBlock(*made.archive, made.block));
  ASSIGN_OR_RETURN(made.truth, ReadText(*source, made.block.unpacked_size()));
  return made;
}

struct Written {
  std::shared_ptr<const Bytes> bytes;
  std::vector<uint64_t> parts;
};
// The stretches take no time unless `seconds` says so.
absl::StatusOr<Written> Write(
    ByteSource &source, uint64_t size, uint64_t spacing,
    SecondsTo seconds = [](uint64_t /*bytes*/) { return 0.0; }) {
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor file,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
  Written written;
  ASSIGN_OR_RETURN(
      written.parts,
      WriteCheckpoints(source, size, {.bytes = spacing, .seconds = 1}, seconds,
                       file));
  ASSIGN_OR_RETURN(written.bytes, BytesOfFile(std::move(file)));
  return written;
}

absl::StatusOr<Written> Write(const TestBlock &block, uint64_t spacing) {
  ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source, block.Open());
  return Write(*source, block.size(), spacing);
}

absl::StatusOr<std::shared_ptr<const Bytes>> OpenStream(
    const TestBlock &block, std::shared_ptr<const Bytes> checkpoints) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> stream,
                   OpenWithCheckpoints(
                       testing::TempDir(), [&block] { return block.Open(); },
                       *checkpoints, block.size()));
  return Keeping(std::move(stream), {std::move(checkpoints)});
}

class BlockCheckpointsTest : public testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(
    Methods, BlockCheckpointsTest,
    testing::Values("arm", "arm64", "armt", "bcj", "bcj_deflate", "bcj_ppmd",
                    "bcj2", "bcj2_ppmd", "copy", "deflate", "deflate64",
                    "delta", "delta_ppmd", "end_mark", "ia64", "lzma", "lzma2",
                    "mixed", "ppc", "ppmd", "ppmd_forgets", "repeated", "riscv",
                    "sparc"),
    [](const auto &test) { return std::string(test.param); });

TEST_P(BlockCheckpointsTest, EachStretchIsMadeWithoutThoseBeforeIt) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock(GetParam()));
  // Not a multiple of any buffer, and one that is.
  for (uint64_t spacing : {uint64_t{10'007}, uint64_t{65'536}}) {
    ASSERT_OK_AND_ASSIGN(Written checkpoints, Write(block, spacing));
    uint64_t count = (block.size() - 1) / spacing;
    ASSERT_GT(count, 0);
    EXPECT_THAT(checkpoints.parts, SizeIs(count + 1));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> stream,
                         OpenStream(block, checkpoints.bytes));
    ASSERT_EQ(stream->size(), block.size());
    // The last first, so that none goes on from another.
    for (uint64_t i = count + 1; i-- != 0;) {
      uint64_t size = std::min(spacing, block.size() - i * spacing);
      ASSERT_OK_AND_ASSIGN(
          std::string stretch,
          ReadText(*stream, i * spacing, static_cast<size_t>(size)));
      EXPECT_TRUE(stretch == block.truth.substr(i * spacing, size))
          << "from the checkpoint at " << i * spacing;
    }
    EXPECT_THAT(ReadAll(*stream), IsOkAndHolds(block.truth));
  }
}

TEST_P(BlockCheckpointsTest, SurvivesADamagedState) {
  if (absl::StrContains(GetParam(), "ppmd")) {
    GTEST_SKIP() << "Its model is trusted, once its CRC-32 is right.";
  }
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock(GetParam()));
  constexpr uint64_t kBefore = 70'000;
  constexpr uint64_t kAfter = 2'000;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ByteSource> source, block.Open());
  ASSERT_THAT(ReadText(*source, kBefore), IsOk());
  std::string state;
  std::string needed;
  size_t unread = 0;
  ASSERT_THAT(source->Save(state, unread), IsOk());
  ASSERT_THAT(ReadText(*source, kAfter), IsOk());
  ASSERT_THAT(source->SaveNeeded(needed), IsOk());
  auto go_on = [&](std::string_view its_state,
                   std::string_view its_needed) -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> other, block.Open());
    Decoder state_decoder = {.left = its_state};
    Decoder needed_decoder = {.left = its_needed};
    RETURN_IF_ERROR(other->Restore(state_decoder, needed_decoder));
    return ReadText(*other, kAfter);
  };
  EXPECT_THAT(go_on(state, needed),
              IsOkAndHolds(block.truth.substr(kBefore, kAfter)));
  // All of the registers, wherever they lie, and some of the rest.
  size_t step = std::max<size_t>(state.size() / 1500, 1);
  for (size_t i = 0; i < state.size(); i += i < 600 ? 1 : step) {
    for (int bits : {1, 0x80, 0xFF}) {
      std::string damaged = state;
      damaged[i] = static_cast<char>(damaged[i] ^ bits);
      EXPECT_THAT(go_on(damaged, needed).status(), IsOkOrDamage());
    }
  }
  for (size_t i = 0; i < std::min<size_t>(needed.size(), 600); ++i) {
    std::string damaged = needed;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x81);
    EXPECT_THAT(go_on(state, damaged).status(), IsOkOrDamage());
    EXPECT_THAT(go_on(state, needed.substr(0, i)).status(), IsOkOrDamage());
  }
  for (size_t size : {size_t{0}, size_t{7}, state.size() / 2}) {
    EXPECT_THAT(go_on(state.substr(0, size), needed).status(), IsOkOrDamage());
  }
}

TEST(CheckpointsTest, AReadCostsTheSameHoweverMuchLiesBeforeIt) {
  constexpr uint64_t kSpacing = 50'000;
  for (std::string_view name : {"lzma", "mixed", "ppmd", "deflate"}) {
    ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock(name));
    ASSERT_OK_AND_ASSIGN(Written written, Write(block, kSpacing));
    auto checkpoints = std::make_shared<CountedBytes>(written.bytes);
    uint64_t largest_part = *std::ranges::max_element(written.parts);
    // As much as a decoder may read of the archive for a stretch: what does not
    // shrink, and a buffer.
    constexpr uint64_t kMostPacked = kSpacing * 9 / 8 + (uint64_t{256} << 10);
    for (uint64_t offset = 0; offset < block.size(); offset += kSpacing) {
      ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> stream,
                           OpenStream(block, checkpoints));
      block.archive->TakeCount();
      checkpoints->TakeCount();
      size_t at =
          static_cast<size_t>(std::min(offset + kSpacing, block.size()) - 1);
      EXPECT_THAT(ReadText(*stream, at, 1),
                  IsOkAndHolds(block.truth.substr(at, 1)));
      EXPECT_LE(block.archive->TakeCount(), kMostPacked) << name << offset;
      EXPECT_LE(checkpoints->TakeCount(), largest_part + 128) << name << offset;
    }
  }
}

// Reads the last stretch first, so that none goes on from another.
void ExpectRight(const TestBlock &block, const Written &written) {
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> stream,
                       OpenStream(block, written.bytes));
  constexpr uint64_t kStep = 10'000;
  for (uint64_t offset = block.size() / kStep * kStep;; offset -= kStep) {
    size_t size = static_cast<size_t>(std::min(kStep, block.size() - offset));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadText(*stream, offset, size));
    ASSERT_TRUE(text == block.truth.substr(offset, size)) << offset;
    if (offset == 0) break;
  }
}

// Fewer stretches are kept than are read at the same time. One must not go
// while somebody reads it.
TEST(CheckpointsTest, ManyMayReadAtOnce) {
  constexpr uint64_t kSpacing = 10'000;
  constexpr uint32_t kReaders = 8;
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("lzma"));
  ASSERT_OK_AND_ASSIGN(Written written, Write(block, kSpacing));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> stream,
                       OpenStream(block, written.bytes));
  const uint64_t kStretches = block.size() / kSpacing;
  ASSERT_GT(kStretches, kReaders);
  std::vector<std::jthread> readers;
  for (uint32_t reader = 0; reader < kReaders; ++reader) {
    readers.emplace_back([&, reader] {
      for (uint64_t i = 0; i < 100; ++i) {
        uint64_t offset = (i / 3 * 7 + reader * 5) % kStretches * kSpacing;
        ASSERT_OK_AND_ASSIGN(std::string text,
                             ReadText(*stream, offset, kSpacing));
        ASSERT_TRUE(text == block.truth.substr(offset, kSpacing)) << offset;
      }
    });
  }
}

TEST(CheckpointsTest, HangOnNothingButTheStream) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("ppmd"));
  std::vector<std::string> made;
  for (uint8_t junk : {uint8_t{0x55}, uint8_t{0xAA}}) {
    {
      // What the decoder is made in may have been used before.
      std::vector<std::vector<uint8_t>> freed;
      for (size_t size = 1'000; size < 100'000; size += 100) {
        freed.emplace_back(size, junk);
      }
    }
    ASSERT_OK_AND_ASSIGN(Written written, Write(block, 100'000));
    ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*written.bytes));
    made.push_back(std::move(bytes));
  }
  EXPECT_TRUE(made[0] == made[1]);
}

TEST(CheckpointsTest, SlowStretchesAreShorter) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("lzma"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ByteSource> source, block.Open());
  // The noise takes long, and the text takes no time.
  constexpr double kNoise = 200'000;
  ASSERT_OK_AND_ASSIGN(
      Written written,
      Write(*source, block.size(), 400'000, [&](uint64_t bytes) {
        return std::min(static_cast<double>(bytes), kNoise) / 50'000;
      }));
  // Behind each of the first three buffers of 65,536 bytes, and 400,000 later.
  EXPECT_THAT(written.parts, SizeIs(5));
  ExpectRight(block, written);
}

class ForgetsTest : public testing::TestWithParam<std::string_view> {};

// PPMd alone and under filters.
INSTANTIATE_TEST_SUITE_P(Methods, ForgetsTest,
                         testing::Values("ppmd_forgets", "bcj_ppmd",
                                         "bcj2_ppmd", "delta_ppmd"),
                         [](const auto &test) {
                           return std::string(test.param);
                         });

TEST_P(ForgetsTest, CheckpointsWaitForIt) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock(GetParam()));
  auto write = [&](double bytes_a_second) -> absl::StatusOr<Written> {
    ASSIGN_OR_RETURN(std::unique_ptr<ByteSource> source, block.Open());
    return Write(*source, block.size(), block.size(), [&](uint64_t bytes) {
      return static_cast<double>(bytes) / bytes_a_second;
    });
  };
  ASSERT_OK_AND_ASSIGN(Written written, write(100'000));
  EXPECT_GT(written.parts.size(), 3);
  // The model takes up to 1 MiB, and the two LZMA decoders of BCJ2 30,000
  // bytes.
  EXPECT_LT(*std::ranges::max_element(written.parts), 100'000);
  ExpectRight(block, written);
  // Not for ever.
  ASSERT_OK_AND_ASSIGN(written, write(10'000));
  EXPECT_GT(*std::ranges::max_element(written.parts), 500'000);
  ExpectRight(block, written);
}

TEST(CheckpointsTest, AStreamNoLongerThanTheSpacingHasNone) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("lzma"));
  ASSERT_OK_AND_ASSIGN(Written written, Write(block, block.size()));
  EXPECT_THAT(written.parts, SizeIs(1));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> stream,
                       OpenStream(block, written.bytes));
  EXPECT_THAT(ReadAll(*stream), IsOkAndHolds(block.truth));
}

TEST(CheckpointsTest, DamagedOnesAreAnError) {
  constexpr uint64_t kSpacing = 100'000;
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("ppmd"));
  ASSERT_OK_AND_ASSIGN(Written written, Write(block, kSpacing));
  ASSERT_OK_AND_ASSIGN(std::string right, ReadAll(*written.bytes));
  auto read = [&](std::string_view checkpoints) -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> stream,
                     OpenStream(block, InMemory(checkpoints)));
    return ReadText(*stream, kSpacing, 10);
  };
  EXPECT_THAT(read(right), IsOkAndHolds(block.truth.substr(kSpacing, 10)));
  size_t table = right.size() - written.parts.back();
  // The CRC-32, the state, its end, and where the part ends.
  for (size_t at : {size_t{0}, size_t{20}, size_t{written.parts[0] - 1},
                    size_t{table + 8}, size_t{table + 15}}) {
    std::string damaged = right;
    damaged[at] ^= 1;
    EXPECT_THAT(read(damaged), StatusIs(absl::StatusCode::kDataLoss)) << at;
  }
  EXPECT_THAT(read(right.substr(1)), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(read("short"), StatusIs(absl::StatusCode::kDataLoss));
  // More rows than there is room for.
  std::string damaged = right;
  damaged[damaged.size() - 8] ^= 0x40;
  damaged[damaged.size() - 1] ^= 0x40;
  EXPECT_THAT(OpenStream(block, InMemory(damaged)),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CheckpointsTest, AStreamThatEndsTooEarlyIsAnError) {
  std::shared_ptr<const Bytes> bytes = InMemory("0123456789");
  BytesSource source(*bytes);
  EXPECT_THAT(Write(source, 11, 3), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CheckpointsTest, ADecoderWithoutThemIsAnError) {
  ASSERT_OK_AND_ASSIGN(TestBlock block, ReadTestBlock("deflate"));
  // zlib.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<ByteSource> source,
                       OpenBlock(*block.archive, block.block));
  EXPECT_THAT(Write(*source, block.size(), 1000),
              StatusIs(absl::StatusCode::kUnimplemented));
  std::string text;
  Decoder decoder;
  EXPECT_THAT(source->SaveNeeded(text),
              StatusIs(absl::StatusCode::kUnimplemented));
  EXPECT_THAT(source->Restore(decoder, decoder),
              StatusIs(absl::StatusCode::kUnimplemented));
}

}  // namespace
}  // namespace refold
