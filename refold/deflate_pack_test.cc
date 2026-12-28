// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/deflate_pack.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/deflate_run.h"
#include "refold/file_bytes.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

struct Packed {
  std::string contents;
  std::string packed;
  std::string record;
};

absl::StatusOr<Packed> Pack(std::span<const std::string> streams) {
  Packed all;
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  DeflatePackWriter writer(file);
  for (const std::string &stream : streams) {
    uint64_t offset = all.contents.size();
    std::vector<DeflateRun> runs;
    std::unique_ptr<const Bytes> packed = InMemory(stream);
    RETURN_IF_ERROR(
        SplitDeflate(*packed, [&](DeflateRun run,
                                  std::span<const uint8_t> unpacked) {
          runs.push_back(std::move(run));
          all.contents.append(unpacked.begin(), unpacked.end());
          return absl::OkStatus();
        }).status());
    RETURN_IF_ERROR(writer.Add(*packed, runs, *InMemory(all.contents), offset));
    all.packed += stream;
  }
  RETURN_IF_ERROR(writer.Finish().status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  ASSIGN_OR_RETURN(all.record, ReadAll(*bytes));
  return all;
}

absl::StatusOr<std::string> Rebuild(std::string_view contents,
                                    std::string_view record) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> packed,
                   OpenOwning(DeflatePackFunction(), "",
                              Own(InMemory(contents), InMemory(record))));
  return ReadAll(*packed);
}

std::string Numbers(uint64_t count, uint64_t from) {
  std::string text;
  for (uint64_t i = from; i < from + count; ++i)
    absl::StrAppend(&text, i * i, " ");
  return text;
}

TEST(DeflatePackTest, SmallStreamsShareAChunkAndALongOneHasSeveral) {
  std::vector<std::string> streams;
  for (uint64_t i = 0; i < 100; ++i) {
    streams.push_back(ZlibDeflate(Numbers(100, i), 6));
  }
  streams.push_back(ZlibDeflate(Numbers(400'000, 0), 6));
  streams.push_back(ZlibDeflate("the last", 9));
  ASSERT_OK_AND_ASSIGN(Packed all, Pack(streams));
  EXPECT_THAT(Rebuild(all.contents, all.record), IsOkAndHolds(all.packed));
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.contents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  uint64_t many = all.contents.size() >> 18;
  EXPECT_GE(table->count(), many / 2);
  EXPECT_LE(table->count(), many + 2);
}

TEST(DeflatePackTest, AChunkHasNoMorePackedBytesThanItsShare) {
  std::string empty;
  // One stored block without a byte after another.
  for (int i = 0; i < 20'000; ++i) empty += std::string("\0\0\0\xff\xff", 5);
  empty += ZlibDeflate("a", 6);
  std::vector<std::string> streams(60, empty);
  ASSERT_OK_AND_ASSIGN(Packed all, Pack(streams));
  std::unique_ptr<const Bytes> contents_bytes = InMemory(all.contents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(all.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, AllChunks(*table));
  for (const Chunk &chunk : chunks) {
    EXPECT_LE(chunk.packed_size, 2 << 18);
  }
  EXPECT_THAT(Rebuild(all.contents, all.record), IsOkAndHolds(all.packed));
}

TEST(DeflatePackTest, DamageIsAnErrorAndNeverOtherBytes) {
  ASSERT_OK_AND_ASSIGN(Packed all, Pack({{ZlibDeflate(Numbers(50, 0), 6)}}));
  for (size_t i = 0; i < all.record.size(); ++i) {
    std::string record = all.record;
    record[i] = static_cast<char>(record[i] ^ 0x10);
    EXPECT_THAT(Rebuild(all.contents, record),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  for (size_t i = 0; i < all.contents.size(); ++i) {
    std::string contents = all.contents;
    contents[i] = static_cast<char>(contents[i] ^ 0x10);
    EXPECT_THAT(Rebuild(contents, all.record),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(DeflatePackTest, NothingComesFromNothing) {
  ASSERT_OK_AND_ASSIGN(Packed all, Pack({}));
  EXPECT_THAT(Rebuild("", all.record), IsOkAndHolds(""));
}

}  // namespace
}  // namespace refold
