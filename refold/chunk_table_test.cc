// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// That a chunk comes back from its numbers and that none leads outside of the
// files is proven (refold/core/proof/chunk_places_proof.cc), and so are the
// search and the numbers' bytes. What is left is that they are written to a
// file and read from one in the same order, and that checksums find damage.
// crux-llvm runs no system call, and a checksum of any bytes is a formula that
// no solver ends with, so these are tests.
#include "refold/chunk_table.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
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
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/opened_objects.h"
#include "refold/sdk.h"
#include "refold/shared_blocks.h"
#include "refold/testonly/fake_zip.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AnyOf;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::string_view kContents = "abcdefghij";
// Of the chunks below, the first four.
constexpr uint64_t kKeptBytes = 9;

// Packs a chunk as its record and then its contents.
class Rebuilder : public ChunkRebuilder {
 public:
  Rebuilder(const ChunkTable &table, std::vector<size_t> &made)
      : table_(table), made_(made) {}

  absl::StatusOr<std::vector<uint8_t>> Rebuild(size_t index) override {
    made_.push_back(index);
    ASSIGN_OR_RETURN(Chunk chunk, table_.ChunkAt(index));
    ASSIGN_OR_RETURN(std::string packed, table_.RecordOf(chunk));
    ASSIGN_OR_RETURN(std::string contents,
                     ReadText(table_.contents(), chunk.contents_offset,
                              chunk.contents_size));
    packed += contents;
    return std::vector<uint8_t>(packed.begin(), packed.end());
  }

 private:
  const ChunkTable &table_;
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
  std::unique_ptr<const Bytes> contents_bytes = InMemory(kContents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  EXPECT_EQ(table->file_record(), "of the file");
  std::vector<size_t> made;
  SharedBlocks kept(kKeptBytes);
  auto rebuilder = std::make_unique<Rebuilder>(*table, made);
  std::unique_ptr<const Bytes> packed =
      RebuiltChunks(std::move(table), std::move(rebuilder), kept);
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

absl::StatusOr<std::unique_ptr<const Bytes>> OpenPacked(
    std::string_view contents, std::string_view record,
    std::vector<size_t> &made) {
  std::unique_ptr<const Bytes> contents_bytes = InMemory(contents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(record);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents_bytes.get(), *record_bytes));
  static absl::NoDestructor<SharedBlocks> kept(0);
  auto rebuilder = std::make_unique<Rebuilder>(*table, made);
  OpenedObjects inputs;
  inputs.Add(std::move(contents_bytes));
  inputs.Add(std::move(record_bytes));
  return OpenedObjects::Join(
      RebuiltChunks(std::move(table), std::move(rebuilder), *kept),
      std::move(inputs));
}

TEST(ChunkTableTest, EachChunkIsAPart) {
  ASSERT_OK_AND_ASSIGN(std::string record, WriteRecord());
  std::vector<size_t> made;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       OpenPacked(kContents, record, made));
  // Of kPacked.
  const std::vector<uint64_t> ends = {0, 2, 5, 7, 9, 10, 17};
  EXPECT_THAT(packed->PartsFrom(0, 100), IsOkAndHolds(ends));
  // The last byte of the third.
  EXPECT_THAT(packed->PartsFrom(ends[3] - 1, 2),
              IsOkAndHolds(ElementsAre(ends[2], ends[3], ends[4])));
  EXPECT_THAT(packed->PartsFrom(packed->size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
  EXPECT_THAT(made, IsEmpty());
}

// `count` chunks of one or two bytes.
absl::StatusOr<std::string> WriteMany(size_t count, std::string &packed) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(file);
  for (size_t i = 0; i < count; ++i) {
    std::string record(1, static_cast<char>('A' + i));
    size_t size = i % 3 == 0 ? 1 : 0;
    std::string chunk =
        absl::StrCat(record, kContents.substr(i % kContents.size(), size));
    RETURN_IF_ERROR(
        writer.Add(i % kContents.size(), size, bedrock::BlobOf(chunk), record));
    packed += chunk;
  }
  RETURN_IF_ERROR(writer.Finish("of the file").status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

// The table is in groups, of which the last may be full or not.
TEST(ChunkTableTest, EachByteIsFoundInATableOfAnyLength) {
  for (size_t count = 0; count <= 40; ++count) {
    std::string expected;
    ASSERT_OK_AND_ASSIGN(std::string record, WriteMany(count, expected));
    for (size_t i = 0; i < expected.size(); ++i) {
      // Nothing at hand.
      std::vector<size_t> made;
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                           OpenPacked(kContents, record, made));
      ASSERT_EQ(packed->size(), expected.size());
      EXPECT_THAT(ReadText(*packed, i, 1),
                  IsOkAndHolds(std::string(1, expected[i])));
      EXPECT_THAT(made, SizeIs(1));
    }
    std::vector<size_t> made;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                         OpenPacked(kContents, record, made));
    EXPECT_THAT(ReadAll(*packed), IsOkAndHolds(expected));
    EXPECT_THAT(made, SizeIs(count));
  }
}

TEST(ChunkTableTest, NoDamageIsMissed) {
  std::string expected;
  ASSERT_OK_AND_ASSIGN(std::string whole, WriteMany(20, expected));
  std::vector<size_t> made;
  for (size_t i = 0; i < whole.size(); ++i) {
    std::string record = whole;
    record[i] = static_cast<char>(record[i] ^ 1);
    absl::StatusOr<std::unique_ptr<const Bytes>> packed =
        OpenPacked(kContents, record, made);
    if (!packed.ok()) {
      EXPECT_THAT(packed, StatusIs(absl::StatusCode::kDataLoss));
      continue;
    }
    EXPECT_THAT(ReadAll(**packed), StatusIs(absl::StatusCode::kDataLoss)) << i;
    // What does not need the damaged part still comes back, and is right.
    for (size_t at = 0; at < expected.size(); ++at) {
      ASSERT_OK_AND_ASSIGN(packed, OpenPacked(kContents, record, made));
      EXPECT_THAT(ReadText(**packed, at, 1),
                  AnyOf(IsOkAndHolds(std::string(1, expected[at])),
                        StatusIs(absl::StatusCode::kDataLoss)));
    }
  }
  for (size_t size = 0; size < whole.size(); ++size) {
    EXPECT_THAT(OpenPacked(kContents, whole.substr(0, size), made),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  // The contents of another file.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       OpenPacked("abc", whole, made));
  EXPECT_THAT(ReadAll(*packed), StatusIs(absl::StatusCode::kDataLoss));
}

// A record as it lies in the file, put together here on its own, with right
// checksums whatever the numbers are.
struct Form {
  struct Group {
    std::vector<uint64_t> begin;
    // Of each chunk: how far its contents are from those of the one before it,
    // how many they are, its packed bytes, those of its record, its CRC-32.
    std::vector<std::array<uint64_t, 5>> chunks;
  };
  std::string records;
  std::vector<Group> groups;
  // Of each group but the first. The second number is where it is in the file,
  // and what is here is added to it.
  std::vector<std::array<uint64_t, 2>> list;
  std::string file_record;
  // How many chunks, packed bytes and bytes of records.
  std::array<uint64_t, 3> head = {};

  std::string Bytes() const {
    std::string bytes = records;
    std::string places;
    for (size_t i = 0; i < groups.size(); ++i) {
      if (i > 0) {
        AppendNumber(places, list[i - 1][0]);
        AppendNumber(places, bytes.size() + list[i - 1][1]);
      }
      std::string group;
      for (uint64_t number : groups[i].begin) AppendShortNumber(group, number);
      for (const auto &chunk : groups[i].chunks) {
        for (uint64_t number : chunk) AppendShortNumber(group, number);
      }
      bytes += group;
      std::string checked;
      AppendNumber(checked, i == 0 ? 0 : list[i - 1][0]);
      Crc32 crc32;
      crc32.Update(bedrock::BlobOf(checked + group));
      for (int shift = 0; shift < 32; shift += 8) {
        bytes += static_cast<char>(crc32.value() >> shift);
      }
    }
    std::string end;
    AppendText(end, file_record);
    for (uint64_t number : head) AppendShortNumber(end, number);
    AppendNumber(end, end.size());
    AppendHash(end);
    return bytes + places + end;
  }
};

// That of WriteMany.
Form FormOfMany(size_t count) {
  Form form;
  form.file_record = "of the file";
  uint64_t packed_size = 0;
  uint64_t contents_end = 0;
  for (size_t i = 0; i < count; ++i) {
    if (i % 8 == 0) {
      if (i > 0) form.list.push_back({packed_size, 0});
      form.groups.push_back({.begin = {i, i}, .chunks = {}});
      contents_end = 0;
    }
    std::string packed(1, static_cast<char>('A' + i));
    form.records += packed;
    uint64_t offset = i % kContents.size();
    uint64_t size = i % 3 == 0 ? 1 : 0;
    packed += kContents.substr(offset, size);
    Crc32 crc32;
    crc32.Update(bedrock::BlobOf(packed));
    form.groups.back().chunks.push_back({DistanceOf(contents_end, offset), size,
                                         packed.size(), 1, crc32.value()});
    contents_end = offset + size;
    packed_size += packed.size();
  }
  form.head = {count, packed_size, count};
  return form;
}

// Stores have it. If this changes, each function that has such a table needs
// another version.
TEST(ChunkTableTest, TheFormNeverChanges) {
  for (size_t count : {0U, 1U, 8U, 9U, 20U}) {
    std::string packed;
    ASSERT_OK_AND_ASSIGN(std::string record, WriteMany(count, packed));
    EXPECT_EQ(record, FormOfMany(count).Bytes()) << count;
  }
}

// Whoever writes it can say anything, with right checksums.
TEST(ChunkTableTest, WrongNumbersNeverGiveOtherBytes) {
  std::string expected;
  ASSERT_OK_AND_ASSIGN(std::string whole, WriteMany(20, expected));
  Form form = FormOfMany(20);
  std::vector<uint64_t *> numbers;
  for (Form::Group &group : form.groups) {
    for (uint64_t &number : group.begin) numbers.push_back(&number);
    for (auto &chunk : group.chunks) {
      for (uint64_t &number : chunk) numbers.push_back(&number);
    }
  }
  for (auto &place : form.list) {
    for (uint64_t &number : place) numbers.push_back(&number);
  }
  for (uint64_t &number : form.head) numbers.push_back(&number);

  std::vector<size_t> made;
  for (uint64_t *number : numbers) {
    const uint64_t right = *number;
    for (uint64_t wrong :
         {right + 1, right - 1, right + 8, right + 512, uint64_t{1} << 32,
          uint64_t{1} << 61, uint64_t{1} << 63, ~uint64_t{0}}) {
      *number = wrong;
      absl::StatusOr<std::unique_ptr<const Bytes>> packed =
          OpenPacked(kContents, form.Bytes(), made);
      if (!packed.ok()) {
        EXPECT_THAT(packed, StatusIs(absl::StatusCode::kDataLoss));
        continue;
      }
      // Not to read all that it may claim to have.
      EXPECT_THAT(
          ReadText(**packed, 0, expected.size()),
          AnyOf(IsOkAndHolds(expected), StatusIs(absl::StatusCode::kDataLoss),
                StatusIs(absl::StatusCode::kOutOfRange)));
      for (size_t at = 0; at < expected.size(); ++at) {
        EXPECT_THAT(ReadText(**packed, at, 1),
                    AnyOf(IsOkAndHolds(std::string(1, expected[at])),
                          StatusIs(absl::StatusCode::kDataLoss),
                          StatusIs(absl::StatusCode::kOutOfRange)));
      }
    }
    *number = right;
  }
  EXPECT_EQ(form.Bytes(), whole);
}

// A list that leads to another group, whole and right in itself.
TEST(ChunkTableTest, DamageIsOnlyForThoseThatNeedIt) {
  std::string expected;
  ASSERT_OK_AND_ASSIGN(std::string record, WriteMany(20, expected));
  Form form = FormOfMany(20);
  // Behind the records of the chunks is the first group.
  record[form.records.size()] ^= 1;
  std::vector<size_t> made;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       OpenPacked(kContents, record, made));
  const auto kDamage = StatusIs(absl::StatusCode::kDataLoss);
  EXPECT_THAT(packed->PartsFrom(0, 1), kDamage);
  const uint64_t second = form.list[0][0];
  EXPECT_THAT(packed->PartsFrom(second, 100), IsOkAndHolds(SizeIs(13)));

  record[form.records.size()] ^= 1;
  // The last group ends before the list of two, the head and its end.
  size_t head = form.file_record.size() + 8 + 3 + 8 + 32;
  record[record.size() - head - 32 - 1] ^= 1;
  ASSERT_OK_AND_ASSIGN(packed, OpenPacked(kContents, record, made));
  // Up to the end of the second group.
  EXPECT_THAT(packed->PartsFrom(second, 100), IsOkAndHolds(SizeIs(9)));
  EXPECT_THAT(packed->PartsFrom(expected.size() - 1, 1), kDamage);
}

TEST(ChunkTableTest, AGroupInThePlaceOfAnotherIsDamage) {
  std::string expected;
  ASSERT_OK_AND_ASSIGN(std::string whole, WriteMany(40, expected));
  Form form = FormOfMany(40);
  // It has as many packed bytes, but other ones.
  form.groups[1] = form.groups[4];
  std::vector<size_t> made;
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       OpenPacked(kContents, form.Bytes(), made));
  EXPECT_THAT(ReadText(*packed, form.list[0][0], 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(ChunkTableTest, AGroupOfAnyOtherLengthIsDamage) {
  Form form = FormOfMany(20);
  std::vector<size_t> made;
  for (uint64_t more = 1; more < 300; ++more) {
    // The second group begins later, up to behind the end of it.
    form.list[0][1] = more;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                         OpenPacked(kContents, form.Bytes(), made));
    EXPECT_THAT(ReadText(*packed, form.list[0][0], 1),
                StatusIs(absl::StatusCode::kDataLoss));
  }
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
