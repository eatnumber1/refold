// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/slice_chunks.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::SizeIs;

// Its record has as many bytes as it is told.
class SizedCoder {
 public:
  explicit SizedCoder(size_t size) : size_(size) {}

  void IsSlice(bool) {}
  void Gap(uint32_t) {}
  std::vector<uint8_t> Finish() {
    std::vector<uint8_t> record;
    record.resize(size_);
    return record;
  }

 private:
  size_t size_;
};

// One that what reads it would refuse is never written.
TEST(SliceChunksTest, AChunkWithALongRecordIsRest) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor rest,
                       OpenBytes("", testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor record,
                       OpenBytes("", testing::TempDir()));
  SliceChunks<SizedCoder> chunks(1000, 100, rest, record);
  constexpr std::array<uint8_t, 2> kUnitHeader = {1, 2};
  constexpr std::array<uint8_t, 3> kPayload = {3, 4, 5};
  for (size_t size : {100U, 101U, 100U}) {
    ASSERT_THAT(chunks.Rest(bedrock::BlobOf("sound")), IsOk());
    chunks.BeginSlice([&] { return std::make_unique<SizedCoder>(size); });
    chunks.EndSlice(kUnitHeader, kPayload, 4);
    ASSERT_THAT(chunks.End(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(WrittenSlices written, chunks.files().Finish());
  EXPECT_THAT(written.slices, Eq(2U));
  EXPECT_THAT(written.slice_bytes, Eq(10U));

  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> contents, BorrowFile(rest));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> table_bytes,
                       BorrowFile(record));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents.get(), *table_bytes));
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> stored, AllChunks(*table));
  ASSERT_THAT(stored, SizeIs(3));
  constexpr std::array<size_t, 3> kRecords = {100, 0, 100};
  constexpr std::array<size_t, 3> kRests = {5, 14, 5};
  for (size_t i = 0; i < 3; ++i) {
    const Chunk &chunk = stored[i];
    EXPECT_THAT(chunk.record_size, Eq(kRecords[i]));
    EXPECT_THAT(chunk.contents_size, Eq(kRests[i]));
    EXPECT_THAT(chunk.packed_size, Eq(14U));
  }
}

}  // namespace
}  // namespace refold
