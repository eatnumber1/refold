// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/xz_blocks.h"

#include <lzma.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/packing_ways.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Lt;

// `groups` is one of everything if empty.
absl::StatusOr<std::string> Pack(std::string_view content,
                                 std::vector<uint64_t> groups = {},
                                 std::optional<size_t> cores = std::nullopt) {
  if (groups.empty()) groups.push_back(content.size());
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing,
                   Computing::Create(cores));
  ASSIGN_OR_RETURN(uint64_t size,
                   WriteXzBlocks(*computing, *InMemory(content), groups, out));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, BorrowFile(out));
  EXPECT_EQ(file->size(), size);
  return ReadAll(*file);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Unpack(std::string_view packed) {
  return OpenOwning(UnxzFunction(), "", Own(InMemory(packed)));
}

std::string Lines(size_t count) {
  std::string lines;
  for (size_t i = 0; i < count; ++i) {
    lines += "line " + std::to_string(i * 7919 % 100003) + "\n";
  }
  return lines;
}

// No proof: none was tried, as this runs threads, which crux-llvm does not
// have.
TEST(XzBlocksTest, IsTheSameWithAnyNumberOfCores) {
  constexpr size_t kLines = 5000;
  constexpr size_t kGroups = 10;
  constexpr size_t kManyCores = 16;
  std::string content = Lines(kLines);
  std::vector<uint64_t> groups(kGroups, content.size() / kGroups);
  groups.push_back(content.size() % kGroups);
  ASSERT_OK_AND_ASSIGN(std::string one, Pack(content, groups, 1));
  EXPECT_THAT(Pack(content, groups, kManyCores), IsOkAndHolds(one));
}

TEST(XzBlocksTest, WhatWasPackedComesBack) {
  for (const std::string &content :
       {std::string(), std::string("a"), Lines(50000)}) {
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Unpack(packed));
    EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(content));
  }
}

// A file with the same block of one byte again and again, which would take
// WriteXzBlocks long.
absl::StatusOr<std::string> ManyBlocks(size_t count) {
  ASSIGN_OR_RETURN(std::string one, Pack("a"));
  std::span<const uint8_t> bytes = bedrock::BlobOf(one);
  lzma_stream_flags flags;
  EXPECT_EQ(lzma_stream_footer_decode(
                &flags, bytes.last(LZMA_STREAM_HEADER_SIZE).data()),
            LZMA_OK);
  size_t block_end = one.size() - LZMA_STREAM_HEADER_SIZE - flags.backward_size;
  lzma_index *index = nullptr;
  uint64_t memory = UINT64_MAX;
  size_t read = 0;
  EXPECT_EQ(lzma_index_buffer_decode(&index, &memory, nullptr,
                                     bytes.subspan(block_end).data(), &read,
                                     flags.backward_size),
            LZMA_OK);
  absl::Cleanup end = [&] { lzma_index_end(index, nullptr); };
  lzma_index_iter block;
  lzma_index_iter_init(&block, index);
  EXPECT_FALSE(lzma_index_iter_next(&block, LZMA_INDEX_ITER_BLOCK));

  std::string file = one.substr(0, block_end);
  for (size_t i = 1; i < count; ++i) {
    EXPECT_EQ(lzma_index_append(index, nullptr, block.block.unpadded_size,
                                /*uncompressed_size=*/1),
              LZMA_OK);
    file += std::string_view(one).substr(LZMA_STREAM_HEADER_SIZE,
                                         block.block.total_size);
  }
  std::vector<uint8_t> last(lzma_index_size(index) + LZMA_STREAM_HEADER_SIZE);
  size_t written = 0;
  EXPECT_EQ(lzma_index_buffer_encode(index, last.data(), &written, last.size()),
            LZMA_OK);
  flags.backward_size = lzma_index_size(index);
  EXPECT_EQ(lzma_stream_footer_encode(&flags,
                                      std::span(last).subspan(written).data()),
            LZMA_OK);
  file.append(last.begin(), last.end());
  return file;
}

// To open it, its whole index is read. No proof: that is a loop of liblzma.
TEST(XzBlocksTest, TakesALargestNumberOfBlocks) {
  ASSERT_OK_AND_ASSIGN(std::string most, ManyBlocks(kMostXzBlocks));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Unpack(most));
  EXPECT_EQ(bytes->size(), kMostXzBlocks);
  EXPECT_THAT(ReadText(*bytes, kMostXzBlocks - 1, 1), IsOkAndHolds("a"));
  ASSERT_OK_AND_ASSIGN(std::string more, ManyBlocks(kMostXzBlocks + 1));
  EXPECT_THAT(Unpack(more), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(XzBlocksTest, LongBytesAreInBlocks) {
  // The noise tells the blocks apart, and the rest is quick to pack.
  std::string content = Lines(20000);
  content.resize(kXzBlockBytes - 10);
  content += Lines(20000);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
  EXPECT_THAT(packed.size(), Lt(content.size() / 100));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Unpack(packed));
  ASSERT_EQ(bytes->size(), content.size());
  // Over the end of the first block, and then in the first one again.
  EXPECT_THAT(ReadText(*bytes, kXzBlockBytes - 100, 200),
              IsOkAndHolds(content.substr(kXzBlockBytes - 100, 200)));
  EXPECT_THAT(ReadText(*bytes, 5, 1000), IsOkAndHolds(content.substr(5, 1000)));

  EXPECT_THAT(bytes->PartsFrom(0, 9),
              IsOkAndHolds(ElementsAre(0, kXzBlockBytes, content.size())));
  EXPECT_THAT(bytes->PartsFrom(5, 1),
              IsOkAndHolds(ElementsAre(0, kXzBlockBytes)));
  EXPECT_THAT(bytes->PartsFrom(kXzBlockBytes, 1),
              IsOkAndHolds(ElementsAre(kXzBlockBytes, content.size())));
}

TEST(XzBlocksTest, ABlockEndsWithEachGroup) {
  std::string content = Lines(20000);
  uint64_t half = content.size() / 2;
  ASSERT_OK_AND_ASSIGN(std::string one, Pack(content));
  ASSERT_OK_AND_ASSIGN(std::string two,
                       Pack(content, {half, content.size() - half}));
  ASSERT_OK_AND_ASSIGN(std::string first, Pack(content.substr(0, half)));
  // The first block is as if there were nothing after it. The header of the
  // stream has 12 bytes, and what follows the blocks fewer than 100.
  EXPECT_NE(one, two);
  EXPECT_EQ(two.substr(0, first.size() - 100),
            first.substr(0, first.size() - 100));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Unpack(two));
  EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(content));
}

uint64_t SizeBy(std::string_view name, std::span<const uint8_t> data) {
  for (const PackingWay &way : PackingWays()) {
    if (way.name == name) return ValueOrFailure(way.packed_size(data));
  }
  ADD_FAILURE() << "no way " << name;
  return 0;
}

// As a GameCube's sound has: what one byte is like hangs on where in its 8 it
// is.
TEST(XzBlocksTest, FramesOfEightBytesArePackedAsSuch) {
  std::mt19937 random(1);
  std::string content;
  for (uint32_t i = 0; i < 100'000; ++i) {
    content += static_cast<char>(random() % 16 * 16 + i % 8 * 2 + random() % 2);
  }
  std::span<const uint8_t> bytes = bedrock::BlobOf(content);
  uint64_t frames = SizeBy("xz_lc1_lp3_pb3", bytes);
  ASSERT_LT(frames * 100, SizeBy("xz", bytes) * 97);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
  // The headers, the check and the index.
  EXPECT_LT(packed.size(), frames + 200);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> unpacked, Unpack(packed));
  EXPECT_THAT(ReadAll(*unpacked), IsOkAndHolds(content));
}

// Machine code of x86: calls of many functions, and a number after each.
std::string MachineCode(size_t size) {
  std::mt19937 random(1);
  std::string code;
  while (code.size() < size) {
    uint32_t distance =
        random() % 4'000 * 64 - static_cast<uint32_t>(code.size() + 5);
    code.push_back('\xE8');
    for (int shift = 0; shift < 32; shift += 8) {
      code.push_back(static_cast<char>(distance >> shift & 0xFF));
    }
    code.append({'\x6A', static_cast<char>(random() % 16)});
  }
  return code;
}

// Frames of 8 bytes.
std::string Frames(size_t size) {
  std::mt19937 random(1);
  std::string frames(size, '\0');
  for (size_t i = 0; i < size; ++i) {
    frames[i] =
        static_cast<char>(random() % 16 * 16 + i % 8 * 2 + random() % 2);
  }
  return frames;
}

// Such blocks are only tried on a sample. What is best for them is known from
// packing them in each way.
// No proof: none was tried, as a prover would have to follow liblzma's search
// for matches through each byte of a block, three times.
TEST(XzBlocksTest, ABlockIsPackedAboutAsWellAsAnyWayCan) {
  constexpr size_t kMebibyte = size_t{1} << 20;
  std::string scattered(8 * kMebibyte, '\0');
  constexpr size_t kLong = kMebibyte * 7 / 8;
  for (size_t at : {kMebibyte / 8, kMebibyte * 7 / 2}) {
    scattered.replace(at, kLong, Frames(kLong));
  }
  std::string units;
  for (int i = 0; i < 6; ++i) {
    units += MachineCode(kMebibyte / 32) + Frames(kMebibyte * 7 / 32);
  }
  constexpr size_t kFew = size_t{1} << 16;
  constexpr size_t kSome = size_t{1} << 18;
  constexpr uint64_t kSquares = 30'000;
  std::string squares;
  for (uint64_t i = 0; i < kSquares; ++i) {
    absl::StrAppend(&squares, i * i, " ");
  }
  std::string numbers = squares.substr(squares.size() - kFew);
  const std::pair<std::string_view, std::string> kContents[] = {
      {"code", MachineCode(2 * kMebibyte)},
      {"frames", Frames(2 * kMebibyte)},
      // The sample shows less of what the code gains than there is.
      {"code and frames",
       MachineCode(5 * kMebibyte) + Frames(kMebibyte * 7 / 8)},
      {"units", units},
      {"frames between zeros", scattered},
      {"little code", MachineCode(kSome)},
      {"squares", squares},
      // As a program has: its middle is not like its ends.
      {"code between numbers", numbers + MachineCode(kSome) + numbers},
      // One way is the best for all of these, and not for any part.
      {"few squares", squares.substr(0, kFew)},
  };
  for (const auto &[name, content] : kContents) {
    SCOPED_TRACE(name);
    std::span<const uint8_t> bytes = bedrock::BlobOf(content);
    uint64_t least = std::numeric_limits<uint64_t>::max();
    for (std::string_view way : {"xz", "xz_x86", "xz_lc1_lp3_pb3"}) {
      least = std::min(least, SizeBy(way, bytes));
    }
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
    EXPECT_LT(packed.size(), least * 101 / 100 + 200);
  }
}

// Counts the reads.
class CountedBytes : public Bytes {
 public:
  explicit CountedBytes(std::string bytes) : bytes_(InMemory(bytes)) {}
  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    ++reads_;
    return bytes_->ReadAt(offset, out);
  }
  int reads() const { return reads_; }

 private:
  std::unique_ptr<const Bytes> bytes_;
  mutable int reads_ = 0;
};

TEST(XzBlocksTest, WhoeverGoesBackAndForthDecodesEachBlockOnce) {
  std::string content = Lines(3000);
  uint64_t third = content.size() / 3;
  ASSERT_OK_AND_ASSIGN(
      std::string packed,
      Pack(content, {third, third, content.size() - 2 * third}));
  const CountedBytes file(packed);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       OpenOwning(UnxzFunction(), "", Own(View(file))));
  ASSERT_THAT(ReadAll(*bytes), IsOkAndHolds(content));
  int reads = file.reads();
  for (uint64_t offset : {uint64_t{0}, 2 * third, third, uint64_t{5}}) {
    EXPECT_THAT(ReadText(*bytes, offset, 10),
                IsOkAndHolds(content.substr(offset, 10)));
  }
  EXPECT_EQ(file.reads(), reads);
}

TEST(XzBlocksTest, XzCanReadIt) {
  std::string content = Lines(1000);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
  std::vector<uint8_t> in(packed.begin(), packed.end());
  std::vector<uint8_t> out(content.size());
  uint64_t memory = uint64_t{1} << 30;
  size_t read = 0;
  size_t written = 0;
  ASSERT_EQ(
      lzma_stream_buffer_decode(&memory, 0, nullptr, in.data(), &read,
                                in.size(), out.data(), &written, out.size()),
      LZMA_OK);
  EXPECT_EQ(std::string(out.begin(), out.end()), content);
}

TEST(XzBlocksTest, DamageIsAnErrorAndNeverOtherBytes) {
  std::string content = Lines(300);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
  for (size_t at = 0; at < packed.size(); ++at) {
    for (int bit : {0, 5}) {
      std::string bad = packed;
      bad[at] = static_cast<char>(bad[at] ^ 1 << bit);
      absl::StatusOr<std::unique_ptr<const Bytes>> bytes = Unpack(bad);
      if (!bytes.ok()) {
        EXPECT_THAT(bytes, StatusIs(absl::StatusCode::kDataLoss)) << at;
        continue;
      }
      absl::StatusOr<std::string> read = ReadAll(**bytes);
      EXPECT_FALSE(read.ok()) << at;
    }
    absl::StatusOr<std::unique_ptr<const Bytes>> cut =
        Unpack(std::string_view(packed).substr(0, at));
    EXPECT_FALSE(cut.ok()) << at;
  }
}

}  // namespace
}  // namespace refold
