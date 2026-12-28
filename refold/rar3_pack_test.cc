// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps that these stand on are proven alone (DESIGN.md, "What is proven").
// That packed bytes come back is not, and nobody has a proof of it yet: a chunk
// goes through a decoder, a model with megabytes of memory and files, and
// crux-llvm runs no system call and follows each byte on paths of its own.
#include "refold/rar3_pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/chunk_table.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/opened_objects.h"
#include "refold/rar3_chunk_coder.h"
#include "refold/rar3_chunk_head.h"
#include "refold/rar3_chunks.h"
#include "refold/testonly/all_chunks.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/testonly/rar/real_rars.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar3_files.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::ElementsAre;

constexpr uint64_t kNoLimit = std::numeric_limits<uint64_t>::max();
// So that there are many chunks.
constexpr Rar3ChunkLimits kSmallChunks = {.usual_size = size_t{200} << 10};

struct Packed {
  std::string contents;
  std::string record;
  // How many files of each run were taken, and why not the next.
  std::vector<size_t> files;
  std::vector<absl::StatusCode> why;
};

absl::StatusOr<Packed> Pack(std::span<const Rar3File> files,
                            const Rar3ChunkLimits &limits = kSmallChunks,
                            uint64_t most_unpacked = kNoLimit) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor contents,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor record,
                   OpenBytes("", testing::TempDir()));
  Rar3PackWriter writer(contents, record, limits);
  auto take = [&](uint64_t size) {
    if (size > most_unpacked) return false;
    most_unpacked -= size;
    return true;
  };
  Packed packed;
  OpenedObjects read;
  std::vector<Rar3PackedFile> run;
  auto add = [&]() -> absl::Status {
    if (run.empty()) return absl::OkStatus();
    ASSIGN_OR_RETURN(Rar3PackWriter::Added added, writer.Add(run, take));
    EXPECT_EQ(added.why.ok(), added.files == run.size());
    packed.files.push_back(added.files);
    packed.why.push_back(added.why.code());
    run.clear();
    return absl::OkStatus();
  };
  for (const Rar3File &file : files) {
    if (!file.solid) RETURN_IF_ERROR(add());
    run.push_back({.packed = &read.Add(InMemory(file.packed)),
                   .size = file.contents.size(),
                   .solid = file.solid});
  }
  RETURN_IF_ERROR(add());
  ASSIGN_OR_RETURN(uint64_t record_size, writer.Finish());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(contents));
  EXPECT_EQ(bytes->size(), writer.contents_size());
  ASSIGN_OR_RETURN(packed.contents, ReadAll(*bytes));
  ASSIGN_OR_RETURN(bytes, BorrowFile(record));
  EXPECT_EQ(bytes->size(), record_size);
  ASSIGN_OR_RETURN(packed.record, ReadAll(*bytes));
  return packed;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(const std::string &contents,
                                                  const std::string &record) {
  return OpenOwning(Rar4PackFunction(), "",
                    Own(InMemory(contents), InMemory(record)));
}

// Nine chunks or so of one file. All but the first go on with its model.
Rar3File OneModel() {
  std::vector<std::string> parts(8);
  std::mt19937 random(1);
  for (std::string &part : parts) {
    while (part.size() < 60'000) part += std::to_string(random() % 1000);
  }
  Rar3File file;
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  for (const std::string &part : parts) {
    encoder.Add({.contents = part, .ppmd = true, .keep_model = true});
    file.contents += part;
  }
  file.packed = encoder.End();
  return file;
}

// The record of a file without filters, but the chunk that is `changed` tells a
// wrong thing of the model that it goes on with.
absl::StatusOr<std::string> WithAnotherOrder(const Packed &packed,
                                             size_t changed) {
  std::unique_ptr<const Bytes> contents = InMemory(packed.contents);
  std::unique_ptr<const Bytes> record = InMemory(packed.record);
  ASSIGN_OR_RETURN(std::unique_ptr<const ChunkTable> table,
                   ChunkTable::Open(contents.get(), *record));
  ASSIGN_OR_RETURN(std::vector<Chunk> chunks, AllChunks(*table));
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                   Open(packed.contents, packed.record));
  ChunkTableWriter writer(file);
  for (size_t i = 0; i < chunks.size(); ++i) {
    const Chunk &chunk = chunks[i];
    ASSIGN_OR_RETURN(std::string one, table->RecordOf(chunk));
    if (i == changed) {
      Decoder decoder = {.left = one};
      RETURN_IF_ERROR(
          TakeRar3ChunkHead(decoder, {.index = i,
                                      .offset = chunk.contents_offset,
                                      .size = chunk.contents_size,
                                      .contents_size = contents->size()})
              .status());
      std::string head = one.substr(0, one.size() - decoder.left.size());
      Rar3Raw raw = {
          .bytes = bedrock::BlobOf(packed.contents)
                       .first(chunk.contents_offset + chunk.contents_size),
          .begin = chunk.contents_offset};
      ASSIGN_OR_RETURN(Rar3Chunk decoded,
                       DecodeRar3Chunk(bedrock::BlobOf(decoder.left), raw));
      EXPECT_GT(decoded.start.order, 2);
      decoded.start.order = 2;
      std::vector<uint8_t> encoded = EncodeRar3Chunk(decoded, raw);
      one = head + std::string(encoded.begin(), encoded.end());
    }
    ASSIGN_OR_RETURN(std::string original,
                     ReadText(*bytes, chunk.packed_offset, chunk.packed_size));
    RETURN_IF_ERROR(writer.Add(chunk.contents_offset, chunk.contents_size,
                               bedrock::BlobOf(original), one));
  }
  RETURN_IF_ERROR(writer.Finish(table->file_record()).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> made, BorrowFile(file));
  return ReadAll(*made);
}

// What was packed is `files`, and comes back in order, from any place, and each
// chunk alone.
void ExpectPacked(const Packed &packed, std::span<const Rar3File> files) {
  std::string contents;
  std::string all;
  for (const Rar3File &file : files) {
    contents += file.contents;
    all += file.packed;
  }
  // Not EXPECT_EQ, which would print megabytes.
  ASSERT_TRUE(packed.contents == contents);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Open(packed.contents, packed.record));
  ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*bytes));
  ASSERT_TRUE(whole == all);
  EXPECT_THAT(CheckRar3Pack(*InMemory(packed.contents),
                            *InMemory(packed.record), *InMemory(all)),
              IsOk());
  if (all.empty()) return;
  std::mt19937 random(1);
  for (int i = 0; i < 4; ++i) {
    size_t begin = random() % all.size();
    size_t size = std::min<size_t>(all.size() - begin, 1000);
    // Of a new one, which has nothing at hand.
    ASSERT_OK_AND_ASSIGN(bytes, Open(packed.contents, packed.record));
    ASSERT_OK_AND_ASSIGN(std::string part, ReadText(*bytes, begin, size));
    EXPECT_TRUE(part == all.substr(begin, size)) << begin;
  }
}

class RealRarTest : public testing::TestWithParam<std::string> {};

TEST_P(RealRarTest, ItsPackedFilesComeBack) {
  ASSERT_OK_AND_ASSIGN(std::vector<Rar3File> files, FilesOfRealRar(GetParam()));
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files));
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, files));
  // With the chunks that are usual.
  ASSERT_OK_AND_ASSIGN(packed, Pack(files, {}));
  ExpectPacked(packed, files);
}

INSTANTIATE_TEST_SUITE_P(All, RealRarTest, testing::ValuesIn(RealRars()),
                         [](const auto &one) { return one.param; });

class RandomRarTest : public testing::TestWithParam<uint32_t> {};

TEST_P(RandomRarTest, ItsPackedFilesComeBack) {
  std::vector<Rar3File> files = RandomRar3Files(GetParam());
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files));
  ExpectPacked(packed, files);
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomRarTest, testing::Range(0U, 24U));

std::vector<Rar3File> SmallFiles(size_t count, size_t size,
                                 Rar3Encoder &encoder) {
  std::mt19937 random(1);
  std::vector<Rar3File> files;
  for (size_t i = 0; i < count; ++i) {
    Rar3File file;
    while (file.contents.size() < size) {
      file.contents += std::to_string(random() % 1000);
    }
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = file.contents, .ppmd = i % 3 == 0});
    file.packed = encoder.End();
    files.push_back(std::move(file));
  }
  return files;
}

size_t ChunksOf(const Packed &packed) {
  std::unique_ptr<const Bytes> contents_bytes = InMemory(packed.contents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(packed.record);
  auto table = ChunkTable::Open(contents_bytes.get(), *record_bytes);
  EXPECT_THAT(table, IsOk());
  return table.ok() ? (*table)->count() : 0;
}

// The record of one chunk with nothing in it, that says to pack `size` bytes.
absl::StatusOr<std::string> RecordOf(uint64_t size,
                                     std::string_view file_record) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   OpenBytes("", testing::TempDir()));
  ChunkTableWriter writer(file);
  RETURN_IF_ERROR(writer.Add(0, size, bedrock::BlobOf("a"), ""));
  RETURN_IF_ERROR(writer.Finish(file_record).status());
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes, BorrowFile(file));
  return ReadAll(*bytes);
}

TEST(Rar3PackTest, SmallFilesShareAChunk) {
  Rar3Encoder encoder(1);
  std::vector<Rar3File> files = SmallFiles(40, 5'000, encoder);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files, {}));
  EXPECT_EQ(ChunksOf(packed), 1);
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, files));
  // 200,000 bytes in chunks of at most 50,000.
  ASSERT_OK_AND_ASSIGN(packed, Pack(files, {.usual_size = 50'100}));
  EXPECT_EQ(ChunksOf(packed), 4);
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, files));

  // Without PPMd each could be sound, which is slow to make.
  files.clear();
  for (int i = 0; i < 10; ++i) {
    files.push_back(SmallFiles(2, 5'000, encoder).back());
  }
  ASSERT_OK_AND_ASSIGN(packed, Pack(files, {.alone_size = 20'100}));
  EXPECT_EQ(ChunksOf(packed), 3);
  ExpectPacked(packed, files);
}

TEST(Rar3PackTest, WhatIsDamagedIsLeftOut) {
  Rar3Encoder encoder(1);
  std::vector<Rar3File> files = SmallFiles(6, 5'000, encoder);
  // The third and fourth need the second.
  for (size_t i : {size_t{1}, size_t{2}, size_t{3}}) {
    encoder.Begin(/*solid=*/i != 1);
    encoder.Add({.contents = files[i].contents});
    files[i].packed = encoder.End();
    files[i].solid = i != 1;
  }
  std::vector<Rar3File> bad = files;
  bad[2].packed.resize(100);
  bad[5].packed.resize(100);
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(bad));
  EXPECT_THAT(packed.files, ElementsAre(1, 1, 1, 0));
  EXPECT_THAT(packed.why,
              ElementsAre(absl::StatusCode::kOk, absl::StatusCode::kDataLoss,
                          absl::StatusCode::kOk, absl::StatusCode::kDataLoss));
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(
      packed, std::vector<Rar3File>{files[0], files[1], files[4]}));

  // Its contents are whole, but there is too much behind its end to store.
  bad = files;
  bad[0].packed.append(70'000, 'x');
  ASSERT_OK_AND_ASSIGN(packed, Pack(bad));
  EXPECT_THAT(packed.files, ElementsAre(0, 3, 1, 1));
  EXPECT_EQ(packed.why[0], absl::StatusCode::kUnimplemented);
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, std::span(files).subspan(1)));

  // The header says that it is shorter than it is.
  bad = files;
  bad[0].contents.pop_back();
  ASSERT_OK_AND_ASSIGN(packed, Pack(bad));
  EXPECT_THAT(packed.files, ElementsAre(0, 3, 1, 1));
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, std::span(files).subspan(1)));

  ASSERT_OK_AND_ASSIGN(packed, Pack(files, kSmallChunks, 12'000));
  EXPECT_EQ(packed.files[0], 1);
  EXPECT_EQ(packed.files[1], 1);
  EXPECT_EQ(packed.why[1], absl::StatusCode::kResourceExhausted);
}

// The decoder has all bytes of the file then, and passes over the call.
TEST(Rar3PackTest, AFileWithAFilterThatIsNoneBehindItsEndIsLeftOut) {
  Rar3File file;
  // As much as the decoder gives at once.
  while (file.contents.size() < size_t{1} << 16) file.contents += "some text, ";
  file.contents.resize(size_t{1} << 16);
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = file.contents});
  encoder.Add(
      {.contents = "x",
       .calls = {
           {.number = 0, .length = 10, .program = "no program of RAR's"}}});
  file.packed = encoder.End();
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(std::span(&file, 1)));
  EXPECT_THAT(packed.files, ElementsAre(0));
  ExpectPacked(packed, {});
}

// Counts what is read of it.
class CountedBytes final : public Bytes {
 public:
  CountedBytes(std::string bytes, uint64_t &read)
      : bytes_(InMemory(std::move(bytes))), read_(read) {}

  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    read_ += out.size();
    return bytes_->ReadAt(offset, out);
  }

 private:
  std::unique_ptr<const Bytes> bytes_;
  uint64_t &read_;
};

// Nothing in the record says that RAR would have written another symbol, so
// only the comparison finds it.
TEST(Rar3PackTest, WhatIsMadeOtherwiseIsLeftOutAtOnce) {
  std::mt19937 random(1);
  std::vector<Rar3File> files(40);
  Rar3Encoder encoder(1);
  for (size_t i = 0; i < files.size(); ++i) {
    Rar3File &file = files[i];
    file.solid = i != 0;
    size_t size = i == 1 ? 100'000 : 100;
    while (file.contents.size() < size) {
      file.contents += static_cast<char>(random());
    }
    encoder.Begin(file.solid);
    encoder.Add({.contents = file.contents,
                 .ppmd = true,
                 .itself = static_cast<uint8_t>(i == 1 ? 6 : 1)});
    file.packed = encoder.End();
  }
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files, {}));
  EXPECT_THAT(packed.files, ElementsAre(1));
  EXPECT_THAT(packed.why, ElementsAre(absl::StatusCode::kUnimplemented));
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, std::span(files).first(1)));

  // It is not unpacked once for each file.
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor contents,
                       OpenBytes("", testing::TempDir()));
  ASSERT_OK_AND_ASSIGN(bedrock::FileDescriptor record,
                       OpenBytes("", testing::TempDir()));
  Rar3PackWriter writer(contents, record);
  uint64_t read = 0;
  uint64_t size = 0;
  OpenedObjects opened;
  std::vector<Rar3PackedFile> run;
  for (const Rar3File &file : files) {
    size += file.packed.size();
    run.push_back({.packed = &opened.Add(
                       std::make_unique<CountedBytes>(file.packed, read)),
                   .size = file.contents.size(),
                   .solid = file.solid});
  }
  EXPECT_THAT(writer.Add(run, [](uint64_t) { return true; }), IsOk());
  EXPECT_LT(read, 6 * size);
}

TEST(Rar3PackTest, AChunkHasOnlySoManySmallFiles) {
  // Each has a block of its own.
  Rar3Encoder encoder(1);
  std::vector<Rar3File> files(kRar3MostLzBlocks + 10);
  for (Rar3File &file : files) {
    file.contents = "text";
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = file.contents});
    file.packed = encoder.End();
  }
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files, {}));
  EXPECT_EQ(ChunksOf(packed), 2);
  ExpectPacked(packed, files);
}

TEST(Rar3PackTest, NothingPacksToNothing) {
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack({}));
  ExpectPacked(packed, {});
}

// Of no channels it makes zeros of anything, so what was packed cannot be told
// from them.
Rar3FilterCall DeltaOfNoChannels(uint32_t number) {
  Rar3FilterCall call = {
      .number = number, .lead = 1000, .length = 1000, .registers = {0}};
  if (number == 0) call.program = Rar3Program(Rar3Filter::kDelta);
  return call;
}

TEST(Rar3PackTest, WhatAFilterCannotUndoIsPatched) {
  std::vector<Rar3File> files;
  std::mt19937 random(1);
  Rar3Encoder encoder(1);
  for (int i = 0; i < 5; ++i) {
    std::string raw;
    for (int j = 0; j < 3000; ++j) raw += static_cast<char>(random() | 1);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = raw, .calls = {DeltaOfNoChannels(0)}});
    files.push_back({.contents = raw, .packed = encoder.End()});
    files.back().contents.replace(1000, 1000, std::string(1000, '\0'));
  }
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files));
  EXPECT_THAT(packed.files, Each(1));
  // Each brings its patch into the one chunk.
  EXPECT_EQ(ChunksOf(packed), 1);
  ExpectPacked(packed, files);
}

TEST(Rar3PackTest, AMatchReachesIntoWhatIsPatched) {
  std::string block;
  std::mt19937 random(1);
  for (int i = 0; i < 3000; ++i) block += static_cast<char>(random() | 1);
  Rar3File file;
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  for (uint32_t i = 0; i < 20; ++i) {
    block[i * 100] = static_cast<char>(block[i * 100] ^ 2);
    encoder.Add(
        {.contents = block, .calls = {DeltaOfNoChannels(i == 0 ? 0 : 1)}});
    file.contents += block;
    file.contents.replace(file.contents.size() - 2000, 1000,
                          std::string(1000, '\0'));
  }
  file.packed = encoder.End();
  for (size_t size : {900U, 7'000U, 30'000U}) {
    ASSERT_OK_AND_ASSIGN(Packed packed,
                         Pack(std::span(&file, 1), {.usual_size = size}));
    EXPECT_THAT(packed.files, ElementsAre(1));
    EXPECT_GT(ChunksOf(packed), 1);
    ExpectPacked(packed, std::span(&file, 1));
  }
}

TEST(Rar3PackTest, DamageIsAnErrorOrDoesNoHarm) {
  const std::vector<Rar3File> files = RandomRar3Files(3);
  ASSERT_OK_AND_ASSIGN(const Packed kGood,
                       Pack(files, {.usual_size = size_t{40} << 10}));
  std::string all;
  for (const Rar3File &file : files) all += file.packed;
  std::mt19937 random(1);
  int errors = 0;
  for (int i = 0; i < 150; ++i) {
    Packed bad = kGood;
    std::string &text = i % 3 == 0 ? bad.contents : bad.record;
    if (i % 10 == 9) {
      text.resize(random() % text.size());
    } else {
      size_t place = random() % text.size();
      text[place] =
          static_cast<char>(text[place] + 1 + static_cast<int>(random() % 255));
    }
    absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
        Open(bad.contents, bad.record);
    if (!bytes.ok()) {
      EXPECT_THAT(bytes.status(), IsOkOrDamage()) << i;
      ++errors;
      continue;
    }
    absl::StatusOr<std::string> read = ReadAll(**bytes);
    if (!read.ok()) {
      EXPECT_THAT(read.status(), IsOkOrDamage()) << i;
      ++errors;
    } else {
      EXPECT_TRUE(*read == all) << i;
    }
  }
  EXPECT_GT(errors, 140);
}

TEST(Rar3PackTest, OpensOnlyWhatItWrote) {
  EXPECT_THAT(OpenOwning(Rar4PackFunction(), "", Own(InMemory(""))),
              StatusIs(absl::StatusCode::kDataLoss));
  ASSERT_OK_AND_ASSIGN(std::string of_all_files, RecordOf(1, "a"));
  EXPECT_THAT(Open("a", of_all_files), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      OpenOwning(Rar4PackFunction(), "a", Own(InMemory(""), InMemory(""))),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(Rar3PackTest, TheCheckFindsAnyOtherByte) {
  // Each goes on with the first one's model in chunks of its own.
  Rar3File file = OneModel();
  ASSERT_OK_AND_ASSIGN(Packed packed,
                       Pack(std::span(&file, 1), {.usual_size = 50'000}));
  EXPECT_GT(ChunksOf(packed), 5);
  ASSERT_NO_FATAL_FAILURE(ExpectPacked(packed, std::span(&file, 1)));
  std::string other = file.packed;
  other.back() ^= 1;
  EXPECT_THAT(CheckRar3Pack(*InMemory(packed.contents),
                            *InMemory(packed.record), *InMemory(other)),
              StatusIs(absl::StatusCode::kDataLoss));
}

// The chunks between have no symbols, so a reader goes past them.
TEST(Rar3PackTest, AModelGoesOnBehindChunksWithoutPpmd) {
  Rar3File file;
  Rar3Encoder encoder(1);
  std::mt19937 random(1);
  encoder.Begin(/*solid=*/false);
  for (int i = 0; i < 12; ++i) {
    std::string part;
    while (part.size() < 60'000) part += std::to_string(random() % 1000);
    encoder.Add(
        {.contents = part, .ppmd = i % 5 == 0, .keep_model = i % 5 == 0});
    file.contents += part;
  }
  file.packed = encoder.End();
  ASSERT_OK_AND_ASSIGN(Packed packed,
                       Pack(std::span(&file, 1), {.usual_size = 50'000}));
  EXPECT_GE(ChunksOf(packed), 12);
  ExpectPacked(packed, std::span(&file, 1));
}

TEST(Rar3PackTest, AChunkOfTooManyBytesIsDamage) {
  std::string contents(kRar3MostChunk + 1, 'a');
  ASSERT_OK_AND_ASSIGN(std::string record, RecordOf(contents.size(), ""));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                       Open(contents, record));
  EXPECT_THAT(ReadAll(*packed), StatusIs(absl::StatusCode::kDataLoss));
}

// The writer refuses this file, unless it is told not to.
TEST(Rar3PackTest, AModelThatNeedsTooManyChunksIsDamage) {
  Rar3File file;
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  for (int i = 0; i < 32; ++i) {
    std::string symbols = "some text";
    std::string other(size_t{5} << 20, 'a');
    encoder.Add({.contents = symbols, .ppmd = true, .keep_model = true});
    encoder.Add({.contents = other});
    file.contents += symbols + other;
  }
  file.packed = encoder.End();
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(std::span(&file, 1), {}));
  EXPECT_THAT(packed.files, ElementsAre(0));
  ASSERT_OK_AND_ASSIGN(packed,
                       Pack(std::span(&file, 1), {.most_replayed = kNoLimit}));
  ASSERT_THAT(packed.files, ElementsAre(1));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Open(packed.contents, packed.record));
  EXPECT_THAT(ReadText(*bytes, bytes->size() - 1, 1),
              StatusIs(absl::StatusCode::kDataLoss));
}

// A read from front to back goes on with the model that it has, and does not
// look at what a chunk says of it. A read that begins there does.
TEST(Rar3PackTest, TheCheckMakesEachChunkWithoutTheOneBeforeIt) {
  Rar3File file = OneModel();
  ASSERT_OK_AND_ASSIGN(Packed packed,
                       Pack(std::span(&file, 1), {.usual_size = 50'000}));
  ASSERT_OK_AND_ASSIGN(std::string record, WithAnotherOrder(packed, 4));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Open(packed.contents, record));
  ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*bytes));
  ASSERT_TRUE(all == file.packed);
  EXPECT_THAT(CheckRar3Pack(*InMemory(packed.contents), *InMemory(record),
                            *InMemory(file.packed)),
              StatusIs(absl::StatusCode::kDataLoss));
}

// Two files whose chunks go on with models that have learned equally much.
TEST(Rar3PackTest, AChunkDoesNotGoOnWithTheModelOfAnotherFile) {
  std::mt19937 random(1);
  std::vector<Rar3File> files(2);
  Rar3Encoder encoder(1);
  for (Rar3File &file : files) {
    encoder.Begin(/*solid=*/false);
    for (int i = 0; i < 6; ++i) {
      std::string part;
      while (part.size() < 60'000) {
        part += static_cast<char>('a' + random() % 26);
      }
      encoder.Add({.contents = part, .ppmd = true, .keep_model = true});
      file.contents += part;
    }
    file.packed = encoder.End();
  }
  ASSERT_OK_AND_ASSIGN(Packed packed, Pack(files, {.usual_size = 60'000}));
  std::unique_ptr<const Bytes> contents_bytes = InMemory(packed.contents);
  std::unique_ptr<const Bytes> record_bytes = InMemory(packed.record);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const ChunkTable> table,
                       ChunkTable::Open(contents_bytes.get(), *record_bytes));
  std::vector<uint64_t> begins;
  uint64_t end = 0;
  ASSERT_OK_AND_ASSIGN(std::vector<Chunk> chunks, AllChunks(*table));
  for (const Chunk &chunk : chunks) {
    begins.push_back(end);
    end += chunk.packed_size;
  }
  size_t half = begins.size() / 2;
  ASSERT_GT(half, 3);
  ASSERT_EQ(begins[half], files[0].packed.size());
  std::string all = files[0].packed + files[1].packed;
  for (size_t i = 1; i + 2 < half; ++i) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                         Open(packed.contents, packed.record));
    EXPECT_THAT(ReadText(*bytes, begins[i], 10), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string other,
                         ReadText(*bytes, begins[half + i + 1], 10));
    EXPECT_TRUE(other == all.substr(begins[half + i + 1], 10)) << i;
  }
}

}  // namespace
}  // namespace refold
