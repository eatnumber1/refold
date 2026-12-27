// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/xz_blocks.h"

#include <lzma.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::Lt;

absl::StatusOr<std::string> Pack(std::string_view content) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(uint64_t size, WriteXzBlocks(*InMemory(content), out));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, BorrowFile(out));
  EXPECT_EQ(file->size(), size);
  return ReadAll(*file);
}

absl::StatusOr<std::shared_ptr<const Bytes>> Unpack(std::string_view packed) {
  return UnxzFunction()->Open("", {InMemory(packed)});
}

std::string Lines(size_t count) {
  std::string lines;
  for (size_t i = 0; i < count; ++i) {
    lines += "line " + std::to_string(i * 7919 % 100003) + "\n";
  }
  return lines;
}

TEST(XzBlocksTest, WhatWasPackedComesBack) {
  for (const std::string &content :
       {std::string(), std::string("a"), Lines(50000)}) {
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes, Unpack(packed));
    EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(content));
  }
}

TEST(XzBlocksTest, LongBytesAreInBlocks) {
  // The noise tells the blocks apart, and the rest is quick to pack.
  std::string content = Lines(20000);
  content.resize(kXzBlockBytes - 10);
  content += Lines(20000);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content));
  EXPECT_THAT(packed.size(), Lt(content.size() / 100));
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> bytes, Unpack(packed));
  ASSERT_EQ(bytes->size(), content.size());
  // Over the end of the first block, and then in the first one again.
  EXPECT_THAT(ReadText(*bytes, kXzBlockBytes - 100, 200),
              IsOkAndHolds(content.substr(kXzBlockBytes - 100, 200)));
  EXPECT_THAT(ReadText(*bytes, 5, 1000), IsOkAndHolds(content.substr(5, 1000)));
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
      absl::StatusOr<std::shared_ptr<const Bytes>> bytes = Unpack(bad);
      if (!bytes.ok()) continue;
      absl::StatusOr<std::string> read = ReadAll(**bytes);
      EXPECT_FALSE(read.ok()) << at;
    }
    absl::StatusOr<std::shared_ptr<const Bytes>> cut =
        Unpack(std::string_view(packed).substr(0, at));
    EXPECT_FALSE(cut.ok()) << at;
  }
}

}  // namespace
}  // namespace refold
