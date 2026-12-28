// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chunk_table.h"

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
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/shared_blocks.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kContents = "abcdefghij";
// Of the chunks below, the first four.
constexpr uint64_t kKeptBytes = 9;

// Packs a chunk as its record and then its contents.
class Rebuilder : public ChunkRebuilder {
 public:
  Rebuilder(std::shared_ptr<const ChunkTable> table, std::vector<size_t> &made)
      : table_(std::move(table)), made_(made) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    made_.push_back(index);
    const Chunk &chunk = table_->chunks()[index];
    ASSIGN_OR_RETURN(std::string packed, table_->RecordOf(index));
    ASSIGN_OR_RETURN(std::string contents,
                     ReadText(table_->contents(), chunk.contents_offset,
                              chunk.contents_size));
    packed += contents;
    return std::vector<uint8_t>(packed.begin(), packed.end());
  }

 private:
  std::shared_ptr<const ChunkTable> table_;
  std::vector<size_t> &made_;
};

// Six chunks, some of which go back in the contents: "0a", "1bc", "2a", ...
absl::StatusOr<std::string> WriteRecord() {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(file);
  size_t index = 0;
  for (auto [offset, size] : std::vector<std::pair<size_t, size_t>>{
           {0, 1}, {1, 2}, {0, 1}, {9, 1}, {3, 0}, {3, 6}}) {
    std::string record = absl::StrCat(index++);
    std::string packed = absl::StrCat(record, kContents.substr(offset, size));
    RETURN_IF_ERROR(writer.Add(offset, size, bedrock::BlobOf(packed), record));
  }
  ASSIGN_OR_RETURN(uint64_t size, writer.Finish("of the file"));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  EXPECT_EQ(bytes->size(), size);
  return ReadAll(*bytes);
}

constexpr std::string_view kPacked = "0a1bc2a3j45defghi";

TEST(ChunkTableTest, AnyByteComesBackAndTheLastChunksAreKept) {
  ASSERT_OK_AND_ASSIGN(std::string record, WriteRecord());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const ChunkTable> table,
                       ChunkTable::Open(InMemory(kContents), InMemory(record)));
  EXPECT_EQ(table->file_record(), "of the file");
  std::vector<size_t> made;
  std::shared_ptr<const Bytes> packed =
      RebuiltChunks(table, std::make_unique<Rebuilder>(table, made),
                    std::make_shared<SharedBlocks>(kKeptBytes));
  EXPECT_EQ(packed->size(), kPacked.size());
  for (size_t i = kPacked.size(); i > 0; --i) {
    EXPECT_THAT(ReadText(*packed, i - 1, 1),
                IsOkAndHolds(std::string(1, kPacked[i - 1])));
  }
  EXPECT_THAT(made, ElementsAre(5, 4, 3, 2, 1, 0));
  made.clear();
  // Four are kept: 0 to 3.
  EXPECT_THAT(ReadAll(*packed), IsOkAndHolds(std::string(kPacked)));
  EXPECT_THAT(made, ElementsAre(4, 5));
  EXPECT_THAT(ReadText(*packed, kPacked.size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ChunkTableTest, EachChunkIsAPart) {
  ASSERT_OK_AND_ASSIGN(std::string record, WriteRecord());
  ASSERT_OK_AND_ASSIGN(std::shared_ptr<const ChunkTable> table,
                       ChunkTable::Open(InMemory(kContents), InMemory(record)));
  std::vector<size_t> made;
  std::shared_ptr<const Bytes> packed =
      RebuiltChunks(table, std::make_unique<Rebuilder>(table, made),
                    std::make_shared<SharedBlocks>(kKeptBytes));
  std::vector<uint64_t> ends = {0};
  for (const Chunk &chunk : table->chunks()) {
    ends.push_back(ends.back() + chunk.packed_size);
  }
  EXPECT_THAT(packed->PartsFrom(0, 100), IsOkAndHolds(ends));
  // The last byte of the third.
  EXPECT_THAT(packed->PartsFrom(ends[3] - 1, 2),
              IsOkAndHolds(ElementsAre(ends[2], ends[3], ends[4])));
  EXPECT_THAT(packed->PartsFrom(packed->size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(made, IsEmpty());
}

TEST(ChunkTableTest, NoDamageIsMissed) {
  ASSERT_OK_AND_ASSIGN(std::string whole, WriteRecord());
  for (size_t i = 0; i < whole.size(); ++i) {
    std::string record = whole;
    record[i] = static_cast<char>(record[i] ^ 1);
    absl::StatusOr<std::shared_ptr<const ChunkTable>> table =
        ChunkTable::Open(InMemory(kContents), InMemory(record));
    if (!table.ok()) {
      EXPECT_THAT(table, StatusIs(absl::StatusCode::kDataLoss));
      continue;
    }
    // Of a chunk's own record, which only its packed bytes tell.
    EXPECT_LT(i, 6);
    std::vector<size_t> made;
    EXPECT_THAT(ReadAll(*RebuiltChunks(
                    *table, std::make_unique<Rebuilder>(*table, made),
                    std::make_shared<SharedBlocks>(kKeptBytes))),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  for (size_t size = 0; size < whole.size(); ++size) {
    EXPECT_THAT(
        ChunkTable::Open(InMemory(kContents), InMemory(whole.substr(0, size))),
        StatusIs(absl::StatusCode::kDataLoss));
  }
  // The contents of another file.
  EXPECT_THAT(ChunkTable::Open(InMemory("abc"), InMemory(whole)),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ChunkTableTest, AnEmptyChunkIsRefused) {
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor file,
                       OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(file);
  EXPECT_THAT(writer.Add(0, 0, {}, "a"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

}  // namespace
}  // namespace refold
