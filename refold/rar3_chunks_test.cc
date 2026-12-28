// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_chunks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/rar3_chunk_coder.h"
#include "refold/rar3_decoder.h"
#include "refold/rar3_format.h"
#include "refold/rar3_steps.h"
#include "refold/rar3_writer.h"
#include "refold/testonly/rar/real_rars.h"
#include "refold/testonly/rar3_files.h"

namespace refold {
namespace {

using absl_testing::IsOk;
using absl_testing::StatusIs;
using Kind = Rar3Step::Kind;

class StringSource : public ByteSource {
 public:
  explicit StringSource(const std::string &bytes)
      : left_(bedrock::BlobOf(bytes)) {}
  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    size_t count = std::min(out.size(), left_.size());
    std::ranges::copy(left_.first(count), out.begin());
    left_ = left_.subspan(count);
    return count;
  }

 private:
  std::span<const uint8_t> left_;
};

// Tells a builder what it hears, and keeps the bytes that were unpacked before
// a filter was undone.
class Recorder : public Rar3Listener {
 public:
  explicit Recorder(Rar3ChunkBuilder &builder) : builder_(builder) {}

  void Begin(bool solid) {
    if (!solid) first_ = raw_.size();
  }
  const std::vector<uint8_t> &raw() const { return raw_; }

  void OnLzBlock(const Rar3LzHeader &header) override {
    builder_.OnLzBlock(header);
  }
  void OnPpmdBlock(const Rar3PpmdHeader &header) override {
    builder_.OnPpmdBlock(header);
  }
  void OnFilter(std::span<const uint8_t> call) override {
    builder_.OnFilter(call);
  }
  void OnStep(const Rar3Step &step) override {
    builder_.OnStep(step);
    if (step.kind == Kind::kLiteral || step.kind == Kind::kPpmdLiteral) {
      raw_.push_back(step.value);
      return;
    }
    for (uint32_t i = 0; i < step.length; ++i) {
      bool is_there = step.distance <= raw_.size() - first_;
      raw_.push_back(is_there ? raw_[raw_.size() - step.distance] : uint8_t{0});
    }
  }

 private:
  Rar3ChunkBuilder &builder_;
  std::vector<uint8_t> raw_;
  size_t first_ = 0;
};

struct Recorded {
  std::vector<Rar3ChunkBuilder::Built> chunks;
  std::vector<uint8_t> raw;
  std::string packed;
};

absl::StatusOr<Recorded> Record(std::span<const Rar3File> files,
                                size_t usual_size) {
  Recorded recorded;
  Rar3Decoder decoder;
  Rar3ChunkBuilder builder({.usual_size = usual_size});
  Recorder recorder(builder);
  decoder.set_listener(&recorder);
  std::vector<uint8_t> buffer(size_t{1} << 16);
  for (const Rar3File &file : files) {
    StringSource source(file.packed);
    decoder.Begin(source, file.contents.size(), file.solid);
    builder.Begin(file.solid);
    recorder.Begin(file.solid);
    while (true) {
      ASSIGN_OR_RETURN(size_t count, decoder.Read(buffer));
      if (count == 0) break;
    }
    std::span<const uint8_t> packed = bedrock::BlobOf(file.packed);
    size_t written = std::min<size_t>(packed.size(), builder.file_size());
    builder.End(packed.subspan(written));
    recorded.packed += file.packed;
  }
  builder.Finish();
  RETURN_IF_ERROR(builder.status());
  recorded.chunks = std::move(builder.built());
  recorded.raw = recorder.raw();
  return recorded;
}

// Stores each chunk, and makes the packed bytes from that alone, each with a
// writer that knows nothing yet. A chunk without PPMd is also stored without
// the bytes before it.
void ExpectRebuilt(const Recorded &recorded, uint64_t &stored_bytes) {
  size_t place = 0;
  size_t packed_place = 0;
  std::vector<uint8_t> symbols;
  for (const Rar3ChunkBuilder::Built &built : recorded.chunks) {
    size_t reach = built.chunk.start.reach;
    ASSERT_LE(reach, place);
    ASSERT_LE(built.size, kRar3MostChunk);
    Rar3Raw raw = {
        .bytes =
            std::span(recorded.raw).subspan(place - reach, reach + built.size),
        .begin = reach};
    std::vector<uint8_t> stored = EncodeRar3Chunk(built.chunk, raw);
    stored_bytes += stored.size();

    absl::StatusOr<Rar3Chunk> chunk = DecodeRar3Chunk(stored, raw);
    ASSERT_THAT(chunk, IsOk());
    Rar3Writer writer;
    ASSERT_THAT(StartRar3Writer(chunk->start, symbols, writer), IsOk());
    ASSERT_THAT(WriteRar3Chunk(*chunk, raw, built.filters, writer), IsOk());
    std::string packed(writer.out().begin(), writer.out().end());
    // Not EXPECT_EQ, which would print megabytes.
    EXPECT_TRUE(packed == recorded.packed.substr(packed_place, packed.size()))
        << "from " << place;

    if (built.symbols == 0 && chunk->start.order == 0) {
      Rar3Raw alone = {.bytes = raw.bytes.subspan(reach), .begin = 0};
      chunk = DecodeRar3Chunk(EncodeRar3Chunk(built.chunk, alone), alone);
      ASSERT_THAT(chunk, IsOk()) << "alone from " << place;
      ASSERT_THAT(StartRar3Writer(chunk->start, symbols, writer), IsOk());
      ASSERT_THAT(WriteRar3Chunk(*chunk, alone, built.filters, writer), IsOk());
      EXPECT_TRUE(std::ranges::equal(writer.out(), bedrock::BlobOf(packed)))
          << "alone from " << place;
    }

    absl::StatusOr<Rar3Chunk> outline = DecodeRar3Outline(stored, raw);
    ASSERT_THAT(outline, IsOk());
    size_t before = symbols.size();
    ASSERT_THAT(AppendPpmdSymbols(*outline, raw, built.filters, symbols),
                IsOk());
    EXPECT_EQ(symbols.size() - before, built.symbols);
    place += built.size;
    packed_place += packed.size();
  }
  EXPECT_EQ(place, recorded.raw.size());
  EXPECT_EQ(packed_place, recorded.packed.size());
}

// So that there are many places where one begins.
constexpr size_t kSmallChunk = size_t{200} << 10;

class RandomRarTest : public testing::TestWithParam<uint32_t> {};

// These have what rar does not make: many blocks of PPMd that go on with an old
// model, codes that are not the best, and matches that no packer would take.
TEST_P(RandomRarTest, IsMadeAgainFromItsChunks) {
  absl::StatusOr<Recorded> recorded =
      Record(RandomRar3Files(GetParam()), size_t{1} << 20);
  ASSERT_THAT(recorded, IsOk());
  uint64_t stored = 0;
  ExpectRebuilt(*recorded, stored);
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomRarTest, testing::Range(0U, 24U));

class RealRarTest : public testing::TestWithParam<std::string> {};

TEST_P(RealRarTest, IsMadeAgainFromItsChunks) {
  absl::StatusOr<std::vector<Rar3File>> files = FilesOfRealRar(GetParam());
  ASSERT_THAT(files, IsOk());
  absl::StatusOr<Recorded> recorded = Record(*files, kSmallChunk);
  ASSERT_THAT(recorded, IsOk());
  // Those of -m0 pack nothing.
  if (absl::EndsWith(GetParam(), "_m0")) {
    EXPECT_TRUE(files->empty());
  } else {
    EXPECT_GT(recorded->chunks.size(), 5);
  }
  uint64_t stored = 0;
  ExpectRebuilt(*recorded, stored);

  // In whole chunks most choices are foreseen.
  recorded = Record(*files, size_t{4} << 20);
  ASSERT_THAT(recorded, IsOk());
  stored = 0;
  ExpectRebuilt(*recorded, stored);
  EXPECT_LE(stored, recorded->packed.size() / 25 + 16);
}

// Stored data depends on these. If they differ, chunks need a new version, and
// the old one stays.
TEST(Rar3ChunksTest, StoresTheSameBytesForGood) {
  absl::crc32c_t crc = {};
  // Without the bytes before them.
  absl::crc32c_t alone_crc = {};
  for (std::string_view rar : {"rar_4_20_m3", "rar_3_93_m5_solid"}) {
    absl::StatusOr<std::vector<Rar3File>> files = FilesOfRealRar(rar);
    ASSERT_THAT(files, IsOk());
    absl::StatusOr<Recorded> recorded = Record(*files, kSmallChunk);
    ASSERT_THAT(recorded, IsOk());
    size_t place = 0;
    for (const Rar3ChunkBuilder::Built &built : recorded->chunks) {
      size_t reach = built.chunk.start.reach;
      std::vector<uint8_t> stored = EncodeRar3Chunk(
          built.chunk,
          {.bytes = std::span(recorded->raw)
                        .subspan(place - reach, reach + built.size),
           .begin = reach});
      crc = absl::ExtendCrc32c(crc, std::string(stored.begin(), stored.end()));
      if (built.symbols == 0 && built.chunk.start.order == 0) {
        stored = EncodeRar3Chunk(
            built.chunk,
            {.bytes = std::span(recorded->raw).subspan(place, built.size),
             .begin = 0});
        alone_crc = absl::ExtendCrc32c(
            alone_crc, std::string(stored.begin(), stored.end()));
      }
      place += built.size;
    }
  }
  EXPECT_EQ(static_cast<uint32_t>(crc), 0xB718'D101U);
  EXPECT_EQ(static_cast<uint32_t>(alone_crc), 0xE953'48E6U);
}

// A chunk may be damaged. Then it is an error, or gives other bytes.
TEST(Rar3ChunksTest, DamageDoesNoHarm) {
  absl::StatusOr<Recorded> recorded =
      Record(RandomRar3Files(3), size_t{40} << 10);
  ASSERT_THAT(recorded, IsOk());
  std::mt19937 random(1);
  size_t errors = 0;
  size_t others = 0;
  size_t place = 0;
  std::vector<uint8_t> symbols;
  for (const Rar3ChunkBuilder::Built &built : recorded->chunks) {
    size_t reach = built.chunk.start.reach;
    Rar3Raw raw = {
        .bytes =
            std::span(recorded->raw).subspan(place - reach, reach + built.size),
        .begin = reach};
    const std::vector<uint8_t> stored = EncodeRar3Chunk(built.chunk, raw);
    for (int i = 0; i < 12; ++i) {
      std::vector<uint8_t> damaged = stored;
      if (i < 9) {
        // Near the beginning there is more to break.
        damaged[random() % (i % 2 == 0 ? damaged.size() : 60)] ^=
            static_cast<uint8_t>(1 + random() % 255);
      } else {
        damaged.resize(random() % damaged.size());
      }
      absl::StatusOr<Rar3Chunk> chunk = DecodeRar3Chunk(damaged, raw);
      Rar3Writer writer;
      if (!chunk.ok() || !StartRar3Writer(chunk->start, symbols, writer).ok() ||
          !WriteRar3Chunk(*chunk, raw, built.filters, writer).ok()) {
        ++errors;
      } else if (writer.out() != built.packed) {
        ++others;
      }
    }
    ASSERT_THAT(AppendPpmdSymbols(built.chunk, raw, built.filters, symbols),
                IsOk());
    place += built.size;
  }
  EXPECT_GT(errors, 30);
  EXPECT_GT(others, 0);
}

// A block with a code for each symbol, of 9 bits for a literal.
Rar3LzHeader PlainHeader() {
  Rar3LzHeader header;
  for (size_t i = 0; i < header.lengths.size(); ++i) {
    header.lengths[i] = i < kRar3MainSymbols ? 9 : 6;
  }
  return header;
}

// A file whose steps a test says, packed by a writer that does not stop.
class SaidFile {
 public:
  explicit SaidFile(const Rar3ChunkLimits &limits = {}) : builder_(limits) {
    builder_.Begin(/*solid=*/false);
    recorder_.Begin(/*solid=*/false);
    writer_.Begin(/*solid=*/false);
  }

  void Block(const Rar3LzHeader &header) {
    recorder_.OnLzBlock(header);
    EXPECT_THAT(writer_.PutLzBlock(header), IsOk());
  }
  void Block(const Rar3PpmdHeader &header) {
    recorder_.OnPpmdBlock(header);
    EXPECT_THAT(writer_.PutPpmdBlock(header), IsOk());
  }
  void Step(const Rar3Step &step) {
    recorder_.OnStep(step);
    EXPECT_THAT(writer_.PutStep(step), IsOk());
  }
  void Filter() {
    const std::vector<uint8_t> call = {0, 0};
    recorder_.OnFilter(call);
    EXPECT_THAT(writer_.PutFilter(call), IsOk());
  }
  const absl::Status &status() const { return builder_.status(); }

  // Expects that it comes back, and returns its chunks.
  std::vector<Rar3ChunkBuilder::Built> Finish() {
    builder_.End({});
    builder_.Finish();
    EXPECT_THAT(builder_.status(), IsOk());
    writer_.End(0);
    Recorded recorded = {
        .chunks = std::move(builder_.built()),
        .raw = recorder_.raw(),
        .packed = std::string(writer_.out().begin(), writer_.out().end())};
    uint64_t stored = 0;
    ExpectRebuilt(recorded, stored);
    return std::move(recorded.chunks);
  }

 private:
  Rar3ChunkBuilder builder_;
  Recorder recorder_{builder_};
  Rar3Writer writer_;
};

TEST(Rar3ChunksTest, CutsALongBlockWhereItsBytesAreMany) {
  SaidFile file;
  file.Block(PlainHeader());
  std::mt19937 random(1);
  for (int i = 0; i < 0x200; ++i) {
    file.Step({.value = static_cast<uint8_t>(random()), .length = 1});
  }
  // Every 16 matches one says that their low bits are the last ones. So a chunk
  // begins between them.
  for (int i = 0; i < 100'000; ++i) {
    file.Step({.kind = Kind::kMatch,
               .same_low = i % 16 == 1,
               .length = 100 + static_cast<uint32_t>(random() % 20),
               .distance = 0x106});
    file.Step({.value = static_cast<uint8_t>(random()), .length = 1});
  }
  std::vector<Rar3ChunkBuilder::Built> chunks = file.Finish();
  ASSERT_GT(chunks.size(), 1);
  EXPECT_GT(chunks[1].chunk.start.writer.low_repeats, 0);
}

TEST(Rar3ChunksTest, CutsALongBlockWhereItsPackedBytesAreMany) {
  const Rar3ChunkLimits limits = {.alone_size = kRar3MostChunk,
                                  .most_packed = size_t{1} << 20};
  SaidFile file(limits);
  file.Block(PlainHeader());
  std::mt19937 random(1);
  for (int i = 0; i < 2'000'000; ++i) {
    file.Step({.value = static_cast<uint8_t>(random()), .length = 1});
  }
  std::vector<Rar3ChunkBuilder::Built> chunks = file.Finish();
  EXPECT_EQ(chunks.size(), 3);
  EXPECT_EQ(chunks[0].packed.size(), limits.most_packed);
}

// Appends a block of `size` bytes that match nothing, but `matches` times what
// is `distance` before.
void PutBlock(SaidFile &file, std::mt19937 &random, size_t size, size_t matches,
              uint32_t distance) {
  constexpr uint32_t kLength = 20;
  file.Block(PlainHeader());
  size_t literals = size - matches * kLength;
  for (size_t i = 0; i < literals; ++i) {
    file.Step({.value = static_cast<uint8_t>(random()), .length = 1});
    if (matches > 0 && i % (literals / matches) == 0) {
      file.Step(
          {.kind = Kind::kMatch, .length = kLength, .distance = distance});
    }
  }
  file.Step({.kind = Kind::kLzEnd, .value = 1});
}

// A read of a chunk needs the bytes before it, and of sound and video these are
// slow to make. No proof: it is about which chunks a file of megabytes is cut
// into.
TEST(Rar3ChunksTest, WhatHardlyMatchesIsCutIntoShortChunksThatStandAlone) {
  constexpr size_t kBlock = size_t{50} << 10;
  constexpr uint32_t kFar = 200'000;
  const Rar3ChunkLimits limits = {.usual_size = size_t{1} << 20,
                                  .alone_size = size_t{100} << 10};
  std::mt19937 random(1);
  SaidFile file(limits);
  // Most of its chunks have some matches that reach before them.
  for (int i = 0; i < 40; ++i) {
    PutBlock(file, random, kBlock, i < 10 ? 0 : 10, kFar);
  }
  for (const Rar3ChunkBuilder::Built &built : file.Finish()) {
    EXPECT_TRUE(built.is_alone);
    EXPECT_LE(built.size, limits.alone_size + kBlock);
  }

  // Many matches keep it long, but only where they are.
  SaidFile mixed(limits);
  for (int i = 0; i < 80; ++i) {
    PutBlock(mixed, random, kBlock, i >= 20 && i < 60 ? 400 : 0, kFar);
  }
  std::vector<Rar3ChunkBuilder::Built> chunks = mixed.Finish();
  size_t place = 0;
  size_t longest = 0;
  for (const Rar3ChunkBuilder::Built &built : chunks) {
    longest = std::max(longest, built.size);
    if (place + built.size <= 20 * kBlock || place >= 63 * kBlock) {
      EXPECT_TRUE(built.is_alone) << place;
      EXPECT_LE(built.size, limits.alone_size + kBlock) << place;
    } else if (place >= 20 * kBlock && place + built.size <= 60 * kBlock) {
      EXPECT_FALSE(built.is_alone) << place;
    }
    place += built.size;
  }
  EXPECT_GE(longest, limits.usual_size);
}

// A block may be as long as the file.
TEST(Rar3ChunksTest, ALongBlockThatHardlyMatchesIsCutToo) {
  const Rar3ChunkLimits limits = {.alone_size = size_t{100} << 10};
  std::mt19937 random(1);
  SaidFile file(limits);
  PutBlock(file, random, size_t{1} << 20, 0, 0);
  for (const Rar3ChunkBuilder::Built &built : file.Finish()) {
    EXPECT_LE(built.size, limits.alone_size * 3 / 2);
  }
}

TEST(Rar3ChunksTest, CutsWhereEventsAreMany) {
  // Each of these alone could go over the limit.
  SaidFile file;
  file.Block(PlainHeader());
  for (size_t i = 0; i < kRar3MostEvents / 2 - 4; ++i) {
    file.Step({.value = 'a', .length = 1});
    file.Filter();
  }
  for (int i = 0; i < 20; ++i) file.Filter();
  EXPECT_EQ(file.Finish().size(), 2);
}

TEST(Rar3ChunksTest, CutsWhereBlocksAreMany) {
  SaidFile file;
  for (size_t i = 0; i < kRar3MostLzBlocks + 1; ++i) {
    file.Block(PlainHeader());
    file.Step({.kind = Kind::kLzEnd, .value = 1});
  }
  EXPECT_EQ(file.Finish().size(), 2);
}

// It would take much memory for few bytes.
TEST(Rar3ChunksTest, RefusesToReadMoreBlocksThanAChunkHas) {
  for (size_t more : {0U, 1U}) {
    Rar3Chunk chunk;
    for (size_t i = 0; i < kRar3MostLzBlocks + more; ++i) {
      chunk.events.push_back({.kind = Rar3Event::Kind::kLzHeader});
      chunk.events.push_back({.kind = Rar3Event::Kind::kLzEnd, .value = 1});
      chunk.lz_headers.push_back(PlainHeader());
    }
    chunk.events.push_back({.kind = Rar3Event::Kind::kStop});
    absl::Status status =
        DecodeRar3Chunk(EncodeRar3Chunk(chunk, {}), {}).status();
    EXPECT_EQ(status.code(),
              more == 0 ? absl::StatusCode::kOk : absl::StatusCode::kDataLoss);
  }
}

constexpr Rar3PpmdHeader kNewModel = {.flags = kRar3PpmdNewModel | 7};

void PutPpmd(SaidFile &file, int count) {
  for (int i = 0; i < count; ++i) {
    file.Step({.kind = Kind::kPpmdLiteral,
               .value = static_cast<uint8_t>('a' + i % 7),
               .length = 1});
  }
}

TEST(Rar3ChunksTest, AModelMayNotNeedTooMuch) {
  SaidFile learned({.usual_size = 1000, .most_learned = 2000});
  learned.Block(kNewModel);
  PutPpmd(learned, 3000);
  EXPECT_THAT(learned.status(), IsOk());
  PutPpmd(learned, 1);
  EXPECT_THAT(learned.status(), StatusIs(absl::StatusCode::kUnimplemented));

  // A run has few symbols, but what it unpacks to has to be read.
  SaidFile replayed(
      {.usual_size = 1000, .most_learned = 2000, .most_replayed = 2999});
  replayed.Block(kNewModel);
  PutPpmd(replayed, 1);
  for (int i = 0; i < 30; ++i) {
    EXPECT_THAT(replayed.status(), IsOk());
    replayed.Step({.kind = Kind::kPpmdRun, .length = 100, .distance = 1});
  }
  EXPECT_THAT(replayed.status(), IsOk());
  replayed.Step({.kind = Kind::kPpmdRun, .length = 100, .distance = 1});
  EXPECT_THAT(replayed.status(), StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(Rar3ChunksTest, AModelThatIsNotUsedNeedsNothing) {
  SaidFile file(
      {.usual_size = 1000, .most_learned = 2000, .most_replayed = 2500});
  file.Block(kNewModel);
  PutPpmd(file, 2500);
  file.Step({.kind = Kind::kPpmdEnd, .value = 2});
  file.Block(PlainHeader());
  for (int i = 0; i < 1000; ++i) file.Step({.value = 'a', .length = 1});
  file.Step({.kind = Kind::kLzEnd, .value = 1});
  // The chunk of these has the old model where it begins, which is too much.
  file.Block(PlainHeader());
  file.Step({.kind = Kind::kLzEnd, .value = 1});
  // And another needs nothing of the old one.
  file.Block(kNewModel);
  PutPpmd(file, 1500);
  std::vector<Rar3ChunkBuilder::Built> chunks = file.Finish();
  ASSERT_EQ(chunks.size(), 5);
  EXPECT_NE(chunks[2].chunk.start.order, 0);
  EXPECT_EQ(chunks[3].chunk.start.order, 0);
  EXPECT_EQ(chunks[4].chunk.start.learned, 1000);
}

TEST(Rar3ChunksTest, AModelThatBeganAnewNeedsWhatCameThen) {
  constexpr uint64_t kMost = 1'000'000;
  SaidFile file({.usual_size = 100'000, .most_replayed = kMost});
  // Its memory is of 1 MiB.
  file.Block(kNewModel);
  std::mt19937 random(1);
  for (uint64_t i = 0; i < 2 * kMost; ++i) {
    file.Step({.kind = Kind::kPpmdLiteral,
               .value = static_cast<uint8_t>(random() % 40 + 'a'),
               .length = 1});
  }
  file.Finish();
}

TEST(Rar3ChunksTest, RefusesWhatAChunkCannotSay) {
  Rar3ChunkBuilder far;
  far.Begin(/*solid=*/false);
  far.OnLzBlock(PlainHeader());
  far.OnStep({.value = 'a', .length = 1});
  EXPECT_THAT(far.status(), IsOk());
  far.OnStep({.kind = Kind::kMatch, .length = 3, .distance = 2});
  EXPECT_THAT(far.status(), StatusIs(absl::StatusCode::kUnimplemented));

  // Farther than the window, which rar does not do.
  SaidFile copy;
  copy.Block(PlainHeader());
  copy.Step({.value = 'a', .length = 1});
  for (size_t i = 0; i < kRar3Window / 200 + 1; ++i) {
    copy.Step({.kind = Kind::kMatch, .length = 200, .distance = 1});
  }
  copy.Step({.kind = Kind::kLzEnd, .value = 1});
  copy.Block(kNewModel);
  Rar3Step step = {
      .kind = Kind::kPpmdCopy, .length = 40, .distance = kRar3Window};
  copy.Step(step);
  EXPECT_THAT(copy.status(), IsOk());
  ++step.distance;
  copy.Step(step);
  EXPECT_THAT(copy.status(), StatusIs(absl::StatusCode::kUnimplemented));

  Rar3ChunkBuilder tail;
  tail.Begin(/*solid=*/false);
  tail.OnLzBlock(PlainHeader());
  tail.End(std::vector<uint8_t>(kRar3MostTail + 2));
  EXPECT_THAT(tail.status(), StatusIs(absl::StatusCode::kUnimplemented));
}

TEST(Rar3ChunksTest, RefusesAnotherChunksFiltersAndSymbols) {
  Rar3ChunkBuilder builder;
  builder.Begin(/*solid=*/false);
  builder.OnLzBlock(PlainHeader());
  builder.OnFilter(std::vector<uint8_t>{0, 0});
  builder.End({});
  builder.Finish();
  ASSERT_THAT(builder.status(), IsOk());
  const Rar3ChunkBuilder::Built &built = builder.built().front();
  std::vector<Rar3FilterCallBytes> filters = built.filters;
  Rar3Writer writer;
  EXPECT_THAT(WriteRar3Chunk(built.chunk, {}, filters, writer), IsOk());
  filters.push_back(filters.front());
  EXPECT_THAT(WriteRar3Chunk(built.chunk, {}, filters, writer),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(WriteRar3Chunk(built.chunk, {}, {}, writer),
              StatusIs(absl::StatusCode::kDataLoss));

  Rar3Chunk::Start start = {.order = 8, .mebibytes = 1, .learned = 3};
  EXPECT_THAT(StartRar3Writer(start, std::vector<uint8_t>(3), writer), IsOk());
  EXPECT_THAT(StartRar3Writer(start, std::vector<uint8_t>(2), writer),
              StatusIs(absl::StatusCode::kDataLoss));
  // With so many its memory is full, and it begins anew.
  std::mt19937 random(1);
  std::vector<uint8_t> symbols(1'000'000);
  for (uint8_t &symbol : symbols) symbol = static_cast<uint8_t>(random());
  start.learned = static_cast<uint32_t>(symbols.size());
  EXPECT_THAT(StartRar3Writer(start, symbols, writer),
              StatusIs(absl::StatusCode::kDataLoss));
}

std::string NameOf(const testing::TestParamInfo<std::string> &rar) {
  return rar.param;
}
INSTANTIATE_TEST_SUITE_P(All, RealRarTest, testing::ValuesIn(RealRars()),
                         NameOf);

}  // namespace
}  // namespace refold
