// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_decoder.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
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
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/rar3_encoder.h"
#include "refold/testonly/rar3_files.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Not;

class StringSource final : public ByteSource {
 public:
  // `at_end` is what a read behind the last byte gives.
  explicit StringSource(std::string bytes, size_t step = 1'000'000,
                        absl::StatusOr<size_t> at_end = 0)
      : bytes_(std::move(bytes)), step_(step), at_end_(std::move(at_end)) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    std::span<const uint8_t> left = bedrock::BlobOf(bytes_).subspan(done_);
    if (left.empty()) return at_end_;
    size_t count = std::min({out.size(), left.size(), step_});
    std::ranges::copy(left.first(count), out.begin());
    done_ += count;
    return count;
  }

 private:
  std::string bytes_;
  size_t step_;
  absl::StatusOr<size_t> at_end_;
  size_t done_ = 0;
};

absl::StatusOr<std::string> Unpack(Rar3Decoder &decoder, ByteSource &source,
                                   size_t size, bool solid) {
  decoder.Begin(source, size, solid);
  std::string bytes;
  std::vector<uint8_t> buffer(10'007);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, decoder.Read(buffer));
    if (count == 0) return bytes;
    bytes.append(buffer.begin(),
                 buffer.begin() + static_cast<ptrdiff_t>(count));
  }
}

absl::StatusOr<std::string> Unpack(Rar3Decoder &decoder,
                                   const std::string &packed, size_t size,
                                   bool solid = false) {
  StringSource source(packed);
  return Unpack(decoder, source, size, solid);
}

absl::StatusOr<std::string> UnpackAlone(const std::string &packed,
                                        size_t size) {
  Rar3Decoder decoder;
  return Unpack(decoder, packed, size);
}

TEST(Rar3DecoderTest, UnpacksWhatThePackerMakes) {
  for (uint32_t seed = 0; seed < 60; ++seed) {
    Rar3Decoder decoder;
    for (const Rar3File &file : RandomRar3Files(seed)) {
      ASSERT_OK_AND_ASSIGN(
          std::string bytes,
          Unpack(decoder, file.packed, file.contents.size(), file.solid));
      ASSERT_TRUE(bytes == file.contents)
          << seed << ": " << bytes.size() << " differ at "
          << std::ranges::mismatch(bytes, file.contents).in1 - bytes.begin();
    }
  }
}

// Behind the last byte that a file has there can be what the next one needs, as
// the codes of a new block. There is no proof, as crux-llvm does not follow a
// whole decoder.
TEST(Rar3DecoderTest, ASolidFileNeedsTheRestOfTheOneBeforeIt) {
  int whole = 0;
  for (uint32_t seed = 0; seed < 60; ++seed) {
    std::vector<Rar3File> files = RandomRar3Files(seed);
    if (files.size() < 2 || !files[1].solid) continue;
    const std::string &packed = files[0].packed;
    for (size_t cut = 1; cut < std::min<size_t>(packed.size(), 40); ++cut) {
      StringSource source(packed.substr(0, packed.size() - cut), 1'000'000,
                          absl::UnavailableError("The disk does not answer"));
      Rar3Decoder decoder;
      if (!Unpack(decoder, source, files[0].contents.size(), /*solid=*/false)
               .ok()) {
        break;
      }
      ++whole;
      std::string state;
      EXPECT_THAT(decoder.Save(state), StatusIs(absl::StatusCode::kUnavailable))
          << seed << " " << cut;
      ASSERT_THAT(Unpack(decoder, files[1].packed, files[1].contents.size(),
                         /*solid=*/true),
                  StatusIs(absl::StatusCode::kUnavailable))
          << seed << " " << cut;
      // One that needs nothing before it is whole, and so is what follows.
      ASSERT_THAT(
          Unpack(decoder, packed, files[0].contents.size(), /*solid=*/false),
          IsOkAndHolds(files[0].contents));
      EXPECT_THAT(decoder.Save(state), IsOk()) << seed << " " << cut;
    }
  }
  EXPECT_GT(whole, 10);
}

std::string PackedAlone(const Rar3Block &block) {
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  encoder.Add(block);
  return encoder.End();
}

TEST(Rar3DecoderTest, UndoesEachFilterInBothMethods) {
  std::string contents;
  for (int i = 0; i < 5'000; ++i) {
    absl::StrAppend(&contents, "\xE8", i * i, "\xE9", i);
    contents.append(3, i % 2 == 0 ? '\0' : '\xFF');
  }
  for (Rar3Filter filter : kRar3Filters) {
    for (bool ppmd : {false, true}) {
      Rar3Block block = {
          .contents = contents, .ppmd = ppmd, .filter = filter, .lead = 1'000};
      EXPECT_THAT(UnpackAlone(PackedAlone(block), contents.size()),
                  IsOkAndHolds(contents))
          << static_cast<int>(filter);
    }
  }
}

std::string PackedWith(std::string_view contents,
                       const std::vector<Rar3FilterCall> &calls,
                       bool ppmd = false) {
  return PackedAlone({.contents = contents, .ppmd = ppmd, .calls = calls});
}

// What undoing the delta filter makes of them, with one channel.
std::string AfterDelta(std::string_view bytes) {
  std::string out;
  uint8_t last = 0;
  for (char byte : bytes) {
    last = static_cast<uint8_t>(last - static_cast<uint8_t>(byte));
    out.push_back(static_cast<char>(last));
  }
  return out;
}

TEST(Rar3DecoderTest, ReadsEachFormOfAFilterCall) {
  std::string delta = Rar3Program(Rar3Filter::kDelta);
  std::string contents = "some bytes that are long enough for a few filters";
  std::string_view bytes = contents;
  Rar3FilterCall first = {
      .number = 0, .lead = 3, .length = 10, .registers = {1}, .program = delta};
  for (bool ppmd : {false, true}) {
    // The program and the length of the last one again.
    Rar3FilterCall again = {.lead = 20, .registers = {1}};
    EXPECT_THAT(
        UnpackAlone(PackedWith(bytes, {first, again}, ppmd), bytes.size()),
        IsOkAndHolds(
            absl::StrCat(bytes.substr(0, 3), AfterDelta(bytes.substr(3, 10)),
                         bytes.substr(13, 7), AfterDelta(bytes.substr(20, 10)),
                         bytes.substr(30))));
    // Two for the same bytes.
    Rar3FilterCall same = {.lead = 3, .registers = {1}};
    EXPECT_THAT(
        UnpackAlone(PackedWith(bytes, {first, same}, ppmd), bytes.size()),
        IsOkAndHolds(absl::StrCat(bytes.substr(0, 3),
                                  AfterDelta(AfterDelta(bytes.substr(3, 10))),
                                  bytes.substr(13))));
  }
  // The number of a register can be a small negative one, which is more
  // channels than there are bytes. 0xFF of them would not be.
  std::string more(300, 'a');
  first.length = 290;
  first.registers = {0xFFFF'FFFF};
  EXPECT_THAT(
      UnpackAlone(PackedWith(more, {first}), more.size()),
      IsOkAndHolds(absl::StrCat(
          "aaa", std::string(290, static_cast<char>(-'a')), "aaaaaaa")));
}

TEST(Rar3DecoderTest, RefusesFiltersThatRarDoesNotMake) {
  std::string contents(400'000, 'a');
  auto unpack = [&](const std::vector<Rar3FilterCall> &calls) {
    return UnpackAlone(PackedWith(contents, calls), contents.size()).status();
  };
  auto refuses = StatusIs(absl::StatusCode::kDataLoss,
                          ::testing::HasSubstr("Not what RAR"));
  Rar3FilterCall delta = {.number = 0,
                          .lead = 10,
                          .length = 10,
                          .registers = {1},
                          .program = Rar3Program(Rar3Filter::kDelta)};
  Rar3FilterCall e8 = delta;
  e8.program = Rar3Program(Rar3Filter::kE8);
  EXPECT_THAT(unpack({delta}), IsOk());

  Rar3FilterCall unknown = delta;
  unknown.program = "abc";
  EXPECT_THAT(unpack({unknown}), StatusIs(absl::StatusCode::kUnimplemented));
  EXPECT_THAT(unpack({delta, {.number = 3, .lead = 10, .length = 10}}),
              refuses);
  // It begins before the last, or is for other bytes from the same place.
  EXPECT_THAT(unpack({delta, {.lead = 9, .length = 1}}), refuses);
  EXPECT_THAT(unpack({delta, {.lead = 10, .length = 9}}), refuses);

  // Fewer bytes in a line than a pixel has.
  Rar3FilterCall rgb = delta;
  rgb.program = Rar3Program(Rar3Filter::kRgb);
  for (uint32_t stride : {0U, 2U}) {
    rgb.registers = {stride};
    EXPECT_THAT(unpack({rgb}), refuses);
  }

  // They are for no more than RAR's memory for them holds.
  delta.length = 128 << 10;
  EXPECT_THAT(unpack({delta}), IsOk());
  delta.length = (128 << 10) + 1;
  EXPECT_THAT(unpack({delta}), refuses);
  e8.length = 256 << 10;
  EXPECT_THAT(unpack({e8}), IsOk());
  e8.length = (256 << 10) + 1;
  EXPECT_THAT(unpack({e8}), refuses);

  // A small file with many of them would take minutes.
  delta.length = 10;
  std::vector<Rar3FilterCall> calls = {delta};
  calls.resize(32, {.lead = 10, .registers = {1}});
  EXPECT_THAT(unpack(calls), IsOk());
  calls.push_back(calls.back());
  EXPECT_THAT(unpack(calls), refuses);
}

TEST(Rar3DecoderTest, RefusesPpmdThatHasNoModel) {
  // The header has a mark, an order and a size, then comes the coded part.
  std::string rest(1'000, '\0');
  EXPECT_THAT(UnpackAlone("\x80" + rest, 5),
              StatusIs(absl::StatusCode::kDataLoss,
                       ::testing::HasSubstr("Not what RAR")));
  EXPECT_THAT(UnpackAlone("\xA0" + rest, 5),
              StatusIs(absl::StatusCode::kDataLoss,
                       ::testing::HasSubstr("Not what RAR")));
  EXPECT_THAT(UnpackAlone("\xA1" + rest, 5), IsOk());
}

std::string Noise(size_t size) {
  std::mt19937 random(7);
  std::string bytes;
  while (bytes.size() < size) bytes.push_back(static_cast<char>(random()));
  return bytes;
}

TEST(Rar3DecoderTest, ANewBlockForgetsTheLowBitsOfDistances) {
  std::string noise = Noise(1'000);
  // It ends with a distance of 1,000, whose low bits, less 1, are 7. Those of
  // the next, 593, are 0, which a block need not say.
  std::string first = noise + noise.substr(0, 100);
  std::string second = noise.substr(507, 100);
  for (uint32_t seed = 0; seed < 20; ++seed) {
    Rar3Encoder encoder(seed);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = first});
    encoder.Add({.contents = second});
    std::string contents = first + second;
    EXPECT_THAT(UnpackAlone(encoder.End(), contents.size()),
                IsOkAndHolds(contents))
        << seed;
  }
}

TEST(Rar3DecoderTest, NothingComesFromBeforeTheFirstFile) {
  std::string noise = Noise(200);
  bool found = false;
  for (uint32_t seed = 0; seed < 20 && !found; ++seed) {
    Rar3Encoder encoder(seed);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = noise, .ppmd = true});
    std::string first = encoder.End();
    encoder.Begin(/*solid=*/true);
    encoder.Add({.contents = noise, .ppmd = true});
    std::string second = encoder.End();
    // Only then it is a copy of the first, but for a few bytes.
    if (second.size() > 30) continue;
    found = true;
    Rar3Decoder decoder;
    EXPECT_THAT(Unpack(decoder, first, noise.size()), IsOkAndHolds(noise));
    EXPECT_THAT(Unpack(decoder, second, noise.size()),
                IsOkAndHolds(::testing::HasSubstr(std::string(150, '\0'))));
  }
  EXPECT_TRUE(found);
}

TEST(Rar3DecoderTest, SaysThatAFileIsCutOrShort) {
  std::string contents(5'000, 'a');
  for (int i = 0; i < 2'000; ++i) absl::StrAppend(&contents, i);
  for (bool ppmd : {false, true}) {
    std::string packed = PackedAlone({.contents = contents, .ppmd = ppmd});
    EXPECT_THAT(
        UnpackAlone(packed.substr(0, packed.size() / 2), contents.size()),
        StatusIs(absl::StatusCode::kDataLoss));
    EXPECT_THAT(UnpackAlone(packed, contents.size() + 1),
                StatusIs(absl::StatusCode::kDataLoss));
    // The end's mark is of use only to the next file.
    EXPECT_THAT(UnpackAlone(packed, contents.size() - 1),
                IsOkAndHolds(contents.substr(0, contents.size() - 1)));
  }
  EXPECT_THAT(UnpackAlone("", 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(UnpackAlone("", 0), IsOkAndHolds(""));
}

TEST(Rar3DecoderTest, ASolidFileDoesNotGoOnWithinAPpmdBlock) {
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = Noise(300'000), .ppmd = true});
  std::string cut = encoder.End();
  cut.resize(cut.size() / 2);
  encoder.Begin(/*solid=*/true);
  encoder.Add({.contents = "a text"});
  std::string second = encoder.End();
  Rar3Decoder decoder;
  // This much of the first is there, but not the end of its block.
  EXPECT_THAT(Unpack(decoder, cut, 100), IsOkAndHolds(::testing::SizeIs(100)));
  EXPECT_THAT(Unpack(decoder, second, 6, /*solid=*/true),
              StatusIs(absl::StatusCode::kDataLoss,
                       ::testing::HasSubstr("a file before it")));
}

TEST(Rar3DecoderTest, ASolidFileNeedsTheOneBeforeIt) {
  Rar3Encoder encoder(1);
  std::string text = "a text that is long enough to come again";
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = text});
  std::string first = encoder.End();
  encoder.Begin(/*solid=*/true);
  encoder.Add({.contents = text});
  std::string second = encoder.End();
  Rar3Decoder decoder;
  EXPECT_THAT(Unpack(decoder, first, text.size()), IsOkAndHolds(text));
  EXPECT_THAT(Unpack(decoder, second, text.size(), /*solid=*/true),
              IsOkAndHolds(text));
  EXPECT_THAT(Unpack(decoder, "\xFF", 1),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(Unpack(decoder, second, text.size(), /*solid=*/true),
              StatusIs(absl::StatusCode::kDataLoss,
                       ::testing::HasSubstr("a file before it")));
  // One that is not solid begins anew.
  EXPECT_THAT(Unpack(decoder, first, text.size()), IsOkAndHolds(text));
}

// A decoder that goes on from a checkpoint in the middle of a file.
class RestoredTest : public testing::Test {
 protected:
  static constexpr size_t kBefore = 70'000;
  static constexpr size_t kAfter = 4'000;

  void Begin(std::string contents, std::string packed) {
    contents_ = std::move(contents);
    packed_ = InMemory(std::move(packed));
    BytesSource source(*packed_);
    Rar3Decoder decoder;
    decoder.Begin(source, contents_.size(), false);
    ASSERT_THAT(ReadBytes(decoder, kBefore), IsOk());
    ASSERT_THAT(decoder.Save(state_), IsOk());
    ASSERT_THAT(ReadBytes(decoder, kAfter), IsOk());
    ASSERT_THAT(decoder.SaveNeeded(needed_), IsOk());
  }

  absl::StatusOr<std::string> GoOn(std::string_view state,
                                   std::string_view needed) {
    BytesSource source(*packed_);
    Rar3Decoder decoder;
    Decoder state_decoder = {.left = state};
    Decoder needed_decoder = {.left = needed};
    RETURN_IF_ERROR(decoder.Restore(source, state_decoder, needed_decoder));
    return ReadBytes(decoder, kAfter);
  }

  static absl::StatusOr<std::string> ReadBytes(Rar3Decoder &decoder,
                                               size_t size) {
    std::vector<uint8_t> bytes(size);
    std::span<uint8_t> left = bytes;
    while (!left.empty()) {
      ASSIGN_OR_RETURN(size_t count, decoder.Read(left));
      if (count == 0) return absl::DataLossError("It is too short");
      left = left.subspan(count);
    }
    return std::string(bytes.begin(), bytes.end());
  }

  std::string contents_;
  std::shared_ptr<const Bytes> packed_;
  std::string state_;
  std::string needed_;
};

TEST_F(RestoredTest, SurvivesADamagedState) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i * i, " ");
  Rar3Encoder encoder(1);
  encoder.Begin(/*solid=*/false);
  // Filters that wait for their bytes, and one that is known already.
  std::string_view left = text;
  for (Rar3Filter filter :
       {Rar3Filter::kDelta, Rar3Filter::kE8, Rar3Filter::kRgb}) {
    encoder.Add(
        {.contents = left.substr(0, 30'000), .filter = filter, .lead = 5'000});
    left.remove_prefix(30'000);
  }
  ASSERT_NO_FATAL_FAILURE(Begin(text.substr(0, 90'000), encoder.End()));
  EXPECT_THAT(GoOn(state_, needed_),
              IsOkAndHolds(contents_.substr(kBefore, kAfter)));
  size_t step = std::max<size_t>(state_.size() / 1500, 1);
  for (size_t i = 0; i < state_.size(); i += i < 1000 ? 1 : step) {
    for (int bits : {1, 0x80, 0xFF}) {
      std::string damaged = state_;
      damaged[i] = static_cast<char>(damaged[i] ^ bits);
      EXPECT_THAT(GoOn(damaged, needed_).status(), IsOkOrDamage());
    }
  }
  // One that has unpacked nearly as many bytes as a number can count.
  std::string far;
  uint64_t place = std::numeric_limits<uint64_t>::max() - 10;
  for (uint64_t number : {place, place, place, place, uint64_t{90'000}}) {
    AppendShortNumber(far, number);
  }
  Decoder numbers = {.left = state_};
  for (int i = 0; i < 5; ++i) numbers.ShortNumber();
  EXPECT_THAT(GoOn(absl::StrCat(far, numbers.left), needed_), Not(IsOk()));
  for (size_t i = 0; i < std::min<size_t>(needed_.size(), 600); ++i) {
    std::string damaged = needed_;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x81);
    EXPECT_THAT(GoOn(state_, damaged).status(), IsOkOrDamage());
    EXPECT_THAT(GoOn(state_, needed_.substr(0, i)).status(), IsOkOrDamage());
  }
  for (size_t size = 0; size < state_.size(); size += step) {
    EXPECT_THAT(GoOn(state_.substr(0, size), needed_), Not(IsOk())) << size;
  }
}

}  // namespace
}  // namespace refold
