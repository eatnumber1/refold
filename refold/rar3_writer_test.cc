// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_writer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "bedrock/span_of.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/rar3_code_lengths.h"
#include "refold/rar3_decoder.h"
#include "refold/rar3_format.h"
#include "refold/rar3_ppmd_writer.h"
#include "refold/rar3_steps.h"
#include "refold/testonly/rar/real_rars.h"
#include "refold/testonly/rar3_files.h"

namespace refold {
namespace {

using absl_testing::IsOk;
using absl_testing::StatusIs;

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

// Writes what it is told, and begins again with another writer after every
// `period` steps, which knows nothing but the state and the symbols that the
// model has learned from.
class Rewriter : public Rar3Listener {
 public:
  explicit Rewriter(size_t period) : period_(period) {}

  void Begin(bool solid) { writer_->Begin(solid); }
  std::vector<uint8_t> End() {
    writer_->End(0);
    out_.insert(out_.end(), writer_->out().begin(), writer_->out().end());
    writer_->out().clear();
    return std::exchange(out_, {});
  }

  void OnLzBlock(const Rar3LzHeader &header) override {
    EXPECT_THAT(writer_->PutLzBlock(header), IsOk());
  }
  void OnPpmdBlock(const Rar3PpmdHeader &header) override {
    EXPECT_THAT(writer_->PutPpmdBlock(header), IsOk());
    if ((header.flags & kRar3PpmdNewModel) != 0) {
      order_ = Rar3PpmdOrderOf(header.flags);
      mebibytes_ = header.mebibytes + 1;
    }
  }
  void OnStep(const Rar3Step &step) override {
    uint8_t escape = writer_->state().escape;
    if (writer_->state().block == Rar3Writer::State::Block::kPpmd) {
      Rar3Writer::PpmdSymbols(step, escape, symbols_);
    }
    EXPECT_THAT(writer_->PutStep(step), IsOk());
    if (++steps_ % period_ == 0) Replace();
  }
  void OnFilter(std::span<const uint8_t> call) override {
    if (writer_->state().block == Rar3Writer::State::Block::kPpmd) {
      Rar3Writer::PpmdSymbols(call, writer_->state().escape, symbols_);
    }
    EXPECT_THAT(writer_->PutFilter(call), IsOk());
  }

 private:
  void Replace() {
    auto next = std::make_unique<Rar3Writer>();
    if (writer_->ppmd().has_model()) {
      uint64_t learned = writer_->ppmd().learned();
      ASSERT_LE(learned, symbols_.size());
      ASSERT_THAT(next->ppmd().NewModel(order_, mebibytes_), IsOk());
      next->ppmd().BeginBlock();
      for (uint8_t symbol : std::span(symbols_).last(learned)) {
        next->ppmd().Put(symbol);
      }
      EXPECT_EQ(next->ppmd().learned(), learned);
      next->out().clear();
    }
    ASSERT_THAT(next->Resume(writer_->state()), IsOk());
    out_.insert(out_.end(), writer_->out().begin(), writer_->out().end());
    writer_ = std::move(next);
  }

  size_t period_;
  size_t steps_ = 0;
  std::unique_ptr<Rar3Writer> writer_ = std::make_unique<Rar3Writer>();
  std::vector<uint8_t> out_;
  std::vector<uint8_t> symbols_;
  uint32_t order_ = 0;
  uint32_t mebibytes_ = 0;
};

// `most_rest` bytes may be left at the end that no step says.
void ExpectWritesWhatWasPacked(const std::vector<Rar3File> &files,
                               size_t most_rest) {
  Rar3Decoder decoder;
  Rewriter rewriter(/*period=*/200'000);
  decoder.set_listener(&rewriter);
  std::vector<uint8_t> buffer(size_t{1} << 16);
  for (const Rar3File &file : files) {
    StringSource source(file.packed);
    decoder.Begin(source, file.contents.size(), file.solid);
    rewriter.Begin(file.solid);
    std::string contents;
    while (true) {
      absl::StatusOr<size_t> count = decoder.Read(buffer);
      ASSERT_THAT(count, IsOk());
      if (*count == 0) break;
      contents.append(buffer.begin(),
                      buffer.begin() + static_cast<ptrdiff_t>(*count));
    }
    // Not EXPECT_EQ, which would print megabytes.
    EXPECT_TRUE(contents == file.contents);
    std::vector<uint8_t> packed = rewriter.End();
    std::span<const uint8_t> expected = bedrock::BlobOf(file.packed);
    ASSERT_LE(packed.size(), expected.size());
    EXPECT_LE(expected.size() - packed.size(), most_rest);
    EXPECT_TRUE(std::ranges::equal(packed, expected.first(packed.size())));
  }
}

// The packer of the tests chooses what RAR's own does not: old distances and
// blocks of both methods in any order, headers spelled in odd ways, and models
// that go on from one block to the next.
class Rar3WriterTest : public testing::TestWithParam<uint32_t> {};

TEST_P(Rar3WriterTest, WritesWhatWasPacked) {
  ExpectWritesWhatWasPacked(RandomRar3Files(GetParam()), /*most_rest=*/0);
}

INSTANTIATE_TEST_SUITE_P(Seeds, Rar3WriterTest, testing::Range(0U, 24U));

class Rar3WriterRealTest : public testing::TestWithParam<std::string> {};

TEST_P(Rar3WriterRealTest, WritesWhatRarPacked) {
  absl::StatusOr<std::vector<Rar3File>> files = FilesOfRealRar(GetParam());
  ASSERT_THAT(files, IsOk());
  // Those of -m0 pack nothing.
  EXPECT_EQ(files->empty(), absl::EndsWith(GetParam(), "_m0"));
  // After the last symbol of PPMd RAR writes the end of the block and what is
  // left in the coder, of which a reader needs nothing.
  ExpectWritesWhatWasPacked(*files, /*most_rest=*/10);
}

INSTANTIATE_TEST_SUITE_P(Rars, Rar3WriterRealTest,
                         testing::ValuesIn(RealRars()),
                         [](const auto &rar) { return rar.param; });

TEST(Rar3PpmdWriterTest, CountsWhatAModelLearnedFromUntilItsMemoryIsFull) {
  std::vector<uint8_t> all;
  Rar3PpmdWriter writer(all);
  ASSERT_THAT(writer.NewModel(8, 1), IsOk());
  writer.BeginBlock();
  std::vector<uint8_t> symbols;
  uint32_t state = 1;
  int restarts = 0;
  for (size_t i = 0; i < 1'000'000; ++i) {
    state = state * 1'664'525 + 1'013'904'223;
    symbols.push_back(static_cast<uint8_t>((state >> 24) % 40));
    uint64_t before = writer.learned();
    writer.Put(symbols.back());
    if (writer.learned() != before + 1) {
      EXPECT_EQ(writer.learned(), 0);
      ++restarts;
    }
  }
  EXPECT_GT(restarts, 1);

  std::vector<uint8_t> rest;
  Rar3PpmdWriter other(rest);
  ASSERT_THAT(other.NewModel(8, 1), IsOk());
  other.BeginBlock();
  for (uint8_t symbol : std::span(symbols).last(writer.learned())) {
    other.Put(symbol);
  }
  other.set_coder(writer.coder());
  all.clear();
  rest.clear();
  for (size_t i = 0; i < 100'000; ++i) {
    writer.Put(symbols[i]);
    other.Put(symbols[i]);
  }
  EXPECT_FALSE(all.empty());
  EXPECT_TRUE(all == rest);
}

TEST(Rar3PpmdWriterTest, RefusesWhatIsNoModel) {
  std::vector<uint8_t> out;
  Rar3PpmdWriter writer(out);
  EXPECT_THAT(writer.NewModel(1, 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(writer.NewModel(65, 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(writer.NewModel(8, 0), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(writer.NewModel(8, 257), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_FALSE(writer.has_model());
}

// A block in which each symbol has 9 bits, or 5 or 6 in the small codes.
Rar3LzHeader PlainHeader() {
  Rar3LzHeader header;
  for (size_t i = 0; i < header.lengths.size(); ++i) {
    header.lengths[i] = i < kRar3MainSymbols ? 9 : 6;
  }
  return header;
}

TEST(Rar3WriterTest, RefusesStepsThatNoFileCanSay) {
  using Kind = Rar3Step::Kind;
  const std::vector<Rar3Step> steps = {
      {.kind = Kind::kOldDistance, .value = 4, .length = 2, .distance = 1},
      {.kind = Kind::kOldDistance, .value = 0, .length = 1, .distance = 1},
      {.kind = Kind::kOldDistance, .value = 0, .length = 258, .distance = 1},
      {.kind = Kind::kShort, .length = 2, .distance = 0},
      {.kind = Kind::kShort, .length = 2, .distance = 257},
      {.kind = Kind::kShort, .length = 3, .distance = 1},
      {.kind = Kind::kMatch, .length = 3, .distance = 0},
      {.kind = Kind::kMatch, .length = 2, .distance = 1},
      {.kind = Kind::kMatch, .length = 3, .distance = 0x2000},
      {.kind = Kind::kMatch, .length = 4, .distance = 0x40000},
      {.kind = Kind::kMatch, .length = 259, .distance = 1},
      {.kind = Kind::kMatch, .length = 5, .distance = kRar3Window + 1},
      // The last low bits are 0.
      {.kind = Kind::kMatch, .same_low = true, .length = 3, .distance = 0x102},
      {.kind = Kind::kLzEnd, .value = 3},
      {.kind = Kind::kPpmdLiteral, .length = 1},
      {.kind = static_cast<Kind>(100)},
  };
  for (size_t i = 0; i < steps.size(); ++i) {
    Rar3Writer writer;
    writer.Begin(/*solid=*/false);
    ASSERT_THAT(writer.PutLzBlock(PlainHeader()), IsOk());
    EXPECT_THAT(writer.PutStep(steps[i]), StatusIs(absl::StatusCode::kDataLoss))
        << i;
  }
}

TEST(Rar3WriterTest, RefusesSymbolsThatTheCodeDoesNotHave) {
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  EXPECT_THAT(writer.PutStep({}), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(writer.PutFilter({}), StatusIs(absl::StatusCode::kDataLoss));
  Rar3LzHeader header;
  header.lengths[7] = 1;
  ASSERT_THAT(writer.PutLzBlock(header), IsOk());
  EXPECT_THAT(writer.PutStep({.value = 7, .length = 1}), IsOk());
  EXPECT_THAT(writer.PutStep({.value = 8, .length = 1}),
              StatusIs(absl::StatusCode::kDataLoss));
  // It is in a block still.
  EXPECT_THAT(writer.PutLzBlock(header), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(Rar3WriterTest, RefusesHeadersThatNoFileCanHave) {
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  Rar3LzHeader header = PlainHeader();
  for (Rar3Bits bits :
       {Rar3Bits{.value = 0, .count = 16}, Rar3Bits{.value = 4, .count = 2}}) {
    header.spelling = {bits};
    EXPECT_THAT(writer.PutLzBlock(header),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(writer.PutPpmdBlock({.flags = 0x80 | kRar3PpmdNewModel | 7}),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      writer.PutPpmdBlock({.flags = kRar3PpmdNewModel | 7, .mebibytes = 256}),
      StatusIs(absl::StatusCode::kDataLoss));
}

// Keeps the steps that a decoder tells of.
class StepKeeper : public Rar3Listener {
 public:
  void OnLzBlock(const Rar3LzHeader & /*header*/) override {}
  void OnPpmdBlock(const Rar3PpmdHeader & /*header*/) override {}
  void OnStep(const Rar3Step &step) override { steps.push_back(step); }
  void OnFilter(std::span<const uint8_t> /*call*/) override {}

  std::vector<Rar3Step> steps;
};

// Writes a file of `steps`, and expects that a decoder reads the same.
void ExpectReadBack(std::vector<Rar3Step> steps) {
  steps.push_back({.kind = Rar3Step::Kind::kLzEnd});
  Rar3LzHeader header = PlainHeader();
  // Each length in 5 bits, or 4.
  Rar3RunCode code;
  for (size_t i = 0; i < code.size(); ++i) code[i] = i < 12 ? 4 : 5;
  ASSERT_TRUE(SpellRar3Lengths(
      /*keep=*/false, code,
      Rar3LengthRuns(header.lengths, {}, /*keep=*/false), header.spelling));
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  ASSERT_THAT(writer.PutLzBlock(header), IsOk());
  size_t size = 0;
  for (const Rar3Step &step : steps) {
    ASSERT_THAT(writer.PutStep(step), IsOk());
    size += step.length;
  }
  writer.End(0);
  std::string packed(writer.out().begin(), writer.out().end());
  StringSource source(packed);
  Rar3Decoder decoder;
  StepKeeper keeper;
  decoder.set_listener(&keeper);
  decoder.Begin(source, size, /*solid=*/false);
  std::vector<uint8_t> buffer(size_t{1} << 20);
  while (true) {
    absl::StatusOr<size_t> count = decoder.Read(buffer);
    ASSERT_THAT(count, IsOk());
    if (*count == 0) break;
  }
  ASSERT_EQ(keeper.steps.size(), steps.size());
  for (size_t i = 0; i < steps.size(); ++i) {
    const Rar3Step &read = keeper.steps[i];
    ASSERT_TRUE(read.kind == steps[i].kind && read.value == steps[i].value &&
                read.same_low == steps[i].same_low &&
                read.length == steps[i].length &&
                read.distance == steps[i].distance)
        << "step " << i << ": length " << read.length << " and distance "
        << read.distance << ", not " << steps[i].length << " and "
        << steps[i].distance;
  }
}

TEST(Rar3WriterTest, EveryDistanceIsReadBack) {
  std::vector<Rar3Step> steps;
  steps.reserve(kRar3Window);
  for (uint32_t distance = 1; distance <= kRar3Window; ++distance) {
    steps.push_back({.kind = Rar3Step::Kind::kMatch,
                     .length = kRar3MatchLength + Rar3FarLength(distance),
                     .distance = distance});
  }
  ExpectReadBack(std::move(steps));
}

TEST(Rar3WriterTest, EveryOtherStepIsReadBack) {
  using Kind = Rar3Step::Kind;
  std::vector<Rar3Step> steps;
  for (uint32_t byte = 0; byte < 256; ++byte) {
    steps.push_back({.value = static_cast<uint8_t>(byte), .length = 1});
  }
  for (uint32_t distance = 1; distance <= kRar3ShortDistances; ++distance) {
    steps.push_back({.kind = Kind::kShort,
                     .length = kRar3ShortLength,
                     .distance = distance});
  }
  // The last four distances are 4, 3, 2 and 1 before each match again.
  for (uint32_t more = 0; more < kRar3LengthValues; ++more) {
    for (uint32_t distance : {1U, 0x2000U, 0x40000U}) {
      steps.push_back(
          {.kind = Kind::kMatch,
           .length = kRar3MatchLength + Rar3FarLength(distance) + more,
           .distance = distance});
      steps.push_back({.kind = Kind::kRepeat,
                       .length = steps.back().length,
                       .distance = distance});
    }
    for (uint8_t old = 0; old < 4; ++old) {
      for (uint32_t distance = 1; distance <= 4; ++distance) {
        steps.push_back(
            {.kind = Kind::kMatch, .length = 3, .distance = distance});
      }
      steps.push_back({.kind = Kind::kOldDistance,
                       .value = old,
                       .length = kRar3OldLength + more,
                       .distance = 4U - old});
    }
  }
  ExpectReadBack(std::move(steps));
}

// Two matches that say their low bits, and then as many as say them no more and
// one that does, with `writers` in turn.
std::vector<uint8_t> WriteLowBits(std::span<Rar3Writer> writers) {
  std::vector<uint8_t> out;
  size_t at = 0;
  auto next = [&](const Rar3Step &step) {
    EXPECT_THAT(writers[at].PutStep(step), IsOk());
    size_t to = (at + 1) % writers.size();
    if (to == at) return;
    EXPECT_THAT(writers[to].Resume(writers[at].state()), IsOk());
    out.insert(out.end(), writers[at].out().begin(), writers[at].out().end());
    writers[at].out().clear();
    at = to;
  };
  writers[0].Begin(/*solid=*/false);
  EXPECT_THAT(writers[0].PutLzBlock(PlainHeader()), IsOk());
  Rar3Step match = {
      .kind = Rar3Step::Kind::kMatch, .length = 3, .distance = 0x106};
  next(match);
  match.same_low = true;
  next(match);
  match.same_low = false;
  for (int i = 0; i < kRar3SameLowRepeats; ++i) next(match);
  match.distance = 0x107;
  next(match);
  writers[at].End(0);
  out.insert(out.end(), writers[at].out().begin(), writers[at].out().end());
  return out;
}

TEST(Rar3WriterTest, GoesOnWithinRepeatedLowBits) {
  std::array<Rar3Writer, 1> one;
  std::array<Rar3Writer, 2> two;
  std::vector<uint8_t> expected = WriteLowBits(one);
  // A header's bit; a length and a distance with 4 high bits for each match;
  // and three times the low ones.
  EXPECT_EQ(expected.size(), (1 + 18 * (9 + 6 + 3) + 3 * 6 + 7) / 8);
  EXPECT_EQ(WriteLowBits(two), expected);
}

TEST(Rar3WriterTest, ABlockForgetsTheLowBits) {
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  ASSERT_THAT(writer.PutLzBlock(PlainHeader()), IsOk());
  ASSERT_THAT(
      writer.PutStep(
          {.kind = Rar3Step::Kind::kMatch, .length = 3, .distance = 0x106}),
      IsOk());
  EXPECT_EQ(writer.state().low, 5);
  ASSERT_THAT(writer.PutStep({.kind = Rar3Step::Kind::kLzEnd, .value = 1}),
              IsOk());
  ASSERT_THAT(writer.PutLzBlock(PlainHeader()), IsOk());
  EXPECT_EQ(writer.state().low, 0);
}

TEST(Rar3WriterTest, WritesWhatIsInThePadding) {
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  Rar3LzHeader header;
  // 0 for the end of a block, and no other symbol.
  header.lengths[kRar3EndSymbol] = 1;
  ASSERT_THAT(writer.PutLzBlock(header), IsOk());
  ASSERT_THAT(writer.PutStep({.kind = Rar3Step::Kind::kLzEnd, .value = 1}),
              IsOk());
  header.padding = 0b10110;
  ASSERT_THAT(writer.PutLzBlock(header), IsOk());
  ASSERT_THAT(writer.PutStep({.kind = Rar3Step::Kind::kLzEnd, .value = 1}),
              IsOk());
  ASSERT_THAT(
      writer.PutPpmdBlock({.padding = 0b01101, .flags = kRar3PpmdNewModel | 7}),
      IsOk());
  std::vector<uint8_t> expected = {0b001'10110, 0b001'01101,
                                   0x80 | kRar3PpmdNewModel | 7, 0};
  EXPECT_EQ(writer.out(), expected);

  Rar3Writer last;
  last.Begin(/*solid=*/false);
  ASSERT_THAT(last.PutLzBlock(header), IsOk());
  last.End(0b1010011);
  EXPECT_EQ(last.out(), std::vector<uint8_t>{0b0'1010011});
}

TEST(Rar3WriterTest, RefusesCodesWithTooManySymbols) {
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  Rar3LzHeader header;
  header.lengths[1] = header.lengths[2] = header.lengths[3] = 1;
  EXPECT_THAT(writer.PutLzBlock(header), StatusIs(absl::StatusCode::kDataLoss));
}

TEST(Rar3WriterTest, RefusesPpmdThatNoFileCanSay) {
  using Kind = Rar3Step::Kind;
  Rar3Writer writer;
  writer.Begin(/*solid=*/false);
  // It has no model to go on with.
  EXPECT_THAT(writer.PutPpmdBlock({}), StatusIs(absl::StatusCode::kDataLoss));
  ASSERT_THAT(writer.PutPpmdBlock({.flags = kRar3PpmdNewModel | 7}), IsOk());
  const std::vector<Rar3Step> steps = {
      {.kind = Kind::kPpmdRun, .length = 3, .distance = 1},
      {.kind = Kind::kPpmdRun, .length = 260, .distance = 1},
      {.kind = Kind::kPpmdCopy, .length = 31, .distance = 2},
      {.kind = Kind::kPpmdCopy, .length = 288, .distance = 2},
      {.kind = Kind::kPpmdCopy, .length = 32, .distance = 1},
      {.kind = Kind::kPpmdCopy, .length = 32, .distance = 0x100'0002},
      {.kind = Kind::kPpmdEnd, .value = 1},
      {.kind = Kind::kLiteral, .length = 1},
  };
  for (const Rar3Step &step : steps) {
    EXPECT_THAT(writer.PutStep(step), StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(Rar3WriterTest, RefusesStatesThatNoneCanHave) {
  using Block = Rar3Writer::State::Block;
  Rar3Writer writer;
  Rar3Writer::State state = {.bit_count = 8};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {.bit_count = 1, .bits = 2};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {.low = 16};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {.low_repeats = 16};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {.low_repeats = -1};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {.block = static_cast<Block>(3)};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {};
  state.lengths[0] = state.lengths[1] = state.lengths[2] = 1;
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state = {};
  state.lengths[0] = 16;
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  // The model is not made.
  EXPECT_THAT(writer.Resume({.block = Block::kPpmd}),
              StatusIs(absl::StatusCode::kDataLoss));
  // With so small a range the coder would never come to an end.
  ASSERT_THAT(writer.ppmd().NewModel(8, 1), IsOk());
  state = {.block = Block::kPpmd, .coder = {.low = 0, .range = 0x7FFF}};
  EXPECT_THAT(writer.Resume(state), StatusIs(absl::StatusCode::kDataLoss));
  state.coder.range = 0x8000;
  ASSERT_THAT(writer.Resume(state), IsOk());
  EXPECT_THAT(
      writer.PutStep({.kind = Rar3Step::Kind::kPpmdLiteral, .length = 1}),
      IsOk());
  EXPECT_THAT(writer.Resume({}), IsOk());
}

}  // namespace
}  // namespace refold
