// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar5_decoder.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/rar5_encoder.h"
#include "refold/testonly/rar5_files.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr size_t kDictionary = size_t{1} << 20;

absl::StatusOr<std::string> Unpack(Rar5Decoder &decoder,
                                   const std::string &packed, size_t size,
                                   bool solid = false) {
  std::unique_ptr<const Bytes> bytes = InMemory(packed);
  BytesSource source(*bytes);
  decoder.Begin(source, size, solid);
  std::string unpacked;
  std::vector<uint8_t> buffer(10'007);
  while (true) {
    ASSIGN_OR_RETURN(size_t count, decoder.Read(buffer));
    if (count == 0) return unpacked;
    unpacked.append(buffer.begin(),
                    buffer.begin() + static_cast<ptrdiff_t>(count));
  }
}

absl::StatusOr<std::string> UnpackAlone(const std::string &packed,
                                        size_t size) {
  Rar5Decoder decoder(kDictionary);
  return Unpack(decoder, packed, size);
}

std::string PackedAlone(const Rar5Block &block, size_t window = kDictionary) {
  Rar5Encoder encoder(1, window);
  encoder.Begin(/*solid=*/false);
  encoder.Add(block);
  return encoder.End();
}

// "unrar" (refold/archive_functions_test.cc) shows that libarchive makes the
// same of them.
TEST(Rar5DecoderTest, UnpacksWhatThePackerMakes) {
  for (uint32_t seed = 0; seed < 60; ++seed) {
    Rar5Decoder decoder(kRar5FilesDictionary);
    for (const Rar5File &file : RandomRar5Files(seed)) {
      ASSERT_OK_AND_ASSIGN(
          std::string bytes,
          Unpack(decoder, file.packed, file.contents.size(), file.solid));
      ASSERT_TRUE(bytes == file.contents)
          << seed << ": " << bytes.size() << " differ at "
          << std::ranges::mismatch(bytes, file.contents).in1 - bytes.begin();
    }
  }
}

TEST(Rar5DecoderTest, UndoesTheLongestFilters) {
  std::string contents;
  std::mt19937 random(1);
  while (contents.size() < kLongestRar5Filter + 5'000) {
    absl::StrAppend(&contents, random() % 1'000, "\xE8", random() % 1'000,
                    "\xE9");
    contents.append(4 - contents.size() % 4, '\xEB');
  }
  for (Rar5FilterKind kind : kRar5Filters) {
    Rar5Filter filter = {.kind = kind,
                         .lead = 1'000,
                         .length = kLongestRar5Filter,
                         .channels = 32};
    std::string packed =
        PackedAlone({.contents = contents, .filters = {filter}});
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         UnpackAlone(packed, contents.size()));
    EXPECT_TRUE(bytes == contents) << static_cast<int>(kind);
  }
}

TEST(Rar5DecoderTest, RefusesFiltersThatRarDoesNotMake) {
  const std::string contents(kLongestRar5Filter + 100, 'a');
  auto unpack = [&](const std::vector<Rar5Filter> &filters) {
    return UnpackAlone(PackedAlone({.contents = contents, .filters = filters}),
                       contents.size())
        .status();
  };
  auto refuses =
      StatusIs(absl::StatusCode::kDataLoss, HasSubstr("Not what RAR"));
  Rar5Filter filter = {.kind = Rar5FilterKind::kE8, .length = 10};
  EXPECT_THAT(unpack({filter}), IsOk());
  filter.length = 0;
  EXPECT_THAT(unpack({filter}), refuses);
  filter.length = kLongestRar5Filter + 1;
  EXPECT_THAT(unpack({filter}), refuses);
  filter.length = 10;
  filter.kind = static_cast<Rar5FilterKind>(4);
  EXPECT_THAT(unpack({filter}), refuses);
  filter.kind = Rar5FilterKind::kE8;
  EXPECT_THAT(unpack(std::vector<Rar5Filter>(8'192, filter)), IsOk());
  EXPECT_THAT(unpack(std::vector<Rar5Filter>(8'193, filter)), refuses);
}

TEST(Rar5DecoderTest, RefusesFiltersThatLieOverEachOther) {
  // Each file has one for its bytes 5 to 14, and one that is put behind it.
  Rar5Encoder encoder(1, kDictionary);
  encoder.Begin(/*solid=*/false);
  const std::string contents(100, 'a');
  Rar5Filter filter = {.kind = Rar5FilterKind::kE8, .lead = 5, .length = 10};
  encoder.Add({.contents = "", .filters = {filter}});
  filter.lead = 14;
  encoder.Add({.contents = contents, .filters = {filter}});
  EXPECT_THAT(UnpackAlone(encoder.End(), contents.size()),
              StatusIs(absl::StatusCode::kDataLoss, HasSubstr("Not what RAR")));
  encoder.Begin(/*solid=*/false);
  filter.lead = 5;
  encoder.Add({.contents = "", .filters = {filter}});
  filter.lead = 15;
  encoder.Add({.contents = contents, .filters = {filter}});
  EXPECT_THAT(UnpackAlone(encoder.End(), contents.size()),
              IsOkAndHolds(contents));
}

// A block of so many bytes, all of them zeros.
std::string Block(uint8_t flags, size_t size) {
  auto check = static_cast<uint8_t>(0x5A ^ flags ^ size);
  std::string block = {static_cast<char>(flags), static_cast<char>(check),
                       static_cast<char>(size)};
  return block + std::string(size, '\0');
}

TEST(Rar5DecoderTest, RefusesBlocksThatAreWrong) {
  auto refuses =
      StatusIs(absl::StatusCode::kDataLoss, HasSubstr("Not what RAR"));
  // It has codes that have no symbols.
  EXPECT_THAT(UnpackAlone(Block(0xC7, 200), 5), refuses);
  // The first of all has to have codes.
  EXPECT_THAT(UnpackAlone(Block(0x47, 200), 5), refuses);
  std::string packed = PackedAlone({.contents = "a text"});
  EXPECT_THAT(UnpackAlone(packed, 6), IsOkAndHolds("a text"));
  for (size_t i = 0; i < 3; ++i) {
    std::string damaged = packed;
    damaged[i] = static_cast<char>(damaged[i] ^ 1);
    EXPECT_THAT(UnpackAlone(damaged, 6), refuses) << i;
  }
  // Four bytes for its size.
  std::string long_size = {'\xDF', '\x85', '\0', '\0', '\0', '\0'};
  EXPECT_THAT(UnpackAlone(long_size, 1), refuses);
}

TEST(Rar5DecoderTest, SaysThatAFileIsCutOrShort) {
  std::string contents(5'000, 'a');
  for (int i = 0; i < 2'000; ++i) absl::StrAppend(&contents, i);
  std::string packed = PackedAlone({.contents = contents});
  EXPECT_THAT(UnpackAlone(packed.substr(0, packed.size() / 2), contents.size()),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(UnpackAlone(packed, contents.size() + 1),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(UnpackAlone(packed, contents.size() - 1),
              IsOkAndHolds(contents.substr(0, contents.size() - 1)));
  EXPECT_THAT(UnpackAlone("", 1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(UnpackAlone("", 0), IsOkAndHolds(""));
}

// Puts `flag` in or out of the header of a file's first block.
std::string WithOtherFlag(std::string packed, char flag) {
  packed[0] = static_cast<char>(packed[0] ^ flag);
  packed[1] = static_cast<char>(packed[1] ^ flag);
  return packed;
}

TEST(Rar5DecoderTest, TakesAFileWithDamageBehindItsEnd) {
  std::mt19937 random(1);
  for (size_t size : {size_t{1'000}, size_t{70'000}}) {
    std::string contents;
    while (contents.size() < size) {
      contents.push_back(static_cast<char>(random()));
    }
    std::string packed = PackedAlone({.contents = contents});
    // It does not say that the block is the last.
    std::string endless = WithOtherFlag(packed, 0x40);
    EXPECT_THAT(UnpackAlone(endless, size), IsOkAndHolds(contents));
    EXPECT_THAT(UnpackAlone(endless + "not a block", size),
                IsOkAndHolds(contents));
    EXPECT_THAT(UnpackAlone(endless, size + 1),
                StatusIs(absl::StatusCode::kDataLoss));
    // The next one can use it.
    Rar5Encoder encoder(1, kDictionary);
    encoder.Begin(/*solid=*/false);
    encoder.Add({.contents = contents});
    std::string first = WithOtherFlag(encoder.End(), 0x40);
    encoder.Begin(/*solid=*/true);
    encoder.Add({.contents = contents});
    std::string second = encoder.End();
    Rar5Decoder decoder(kDictionary);
    EXPECT_THAT(Unpack(decoder, first, size), IsOkAndHolds(contents));
    EXPECT_THAT(Unpack(decoder, second, size, /*solid=*/true),
                IsOkAndHolds(contents));
  }
}

// It would else be a byte that the window had long ago, which a checkpoint does
// not have.
TEST(Rar5DecoderTest, ADistanceThatNoCopyHadYetGivesZeros) {
  using Item = Rar5Encoder::Item;
  auto main = [](size_t symbol) {
    return Item{.code = 0, .value = static_cast<uint32_t>(symbol)};
  };
  constexpr size_t kLongest = 4'097;
  std::vector<Item> items = {main('a'),
                             main(kRar5MatchSymbol + 43),
                             {.value = 0x1FF, .bits = 9},
                             // From 1 byte before.
                             {.code = 1, .value = 0}};
  size_t size = 1 + kLongest;
  while (size < 2 * kDictionary + kLongestRar5Filter) {
    items.push_back(main('a'));
    items.push_back(main(kRar5RepeatSymbol));
    size += 1 + kLongest;
  }
  // 9 bytes from the last of the old distances.
  items.push_back(main(kRar5OldDistanceSymbol + 3));
  items.push_back({.code = 3, .value = 7});
  Rar5Encoder encoder(1, kDictionary);
  encoder.Begin(/*solid=*/false);
  encoder.AddItems(items);
  ASSERT_OK_AND_ASSIGN(std::string bytes, UnpackAlone(encoder.End(), size + 9));
  EXPECT_EQ(bytes.find_first_not_of('a'), size);
  EXPECT_EQ(bytes.substr(size), std::string(9, '\0'));
}

TEST(Rar5DecoderTest, SurvivesAnyDamagedByte) {
  std::vector<Rar5File> files = RandomRar5Files(2);
  const Rar5File &file = files.at(0);
  size_t step = std::max<size_t>(file.packed.size() / 500, 1);
  for (size_t i = 0; i < file.packed.size(); i += i < 200 ? 1 : step) {
    std::string damaged = file.packed;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x55);
    EXPECT_THAT(UnpackAlone(damaged, file.contents.size()).status(),
                IsOkOrDamage());
  }
}

TEST(Rar5DecoderTest, ASolidFileNeedsTheOneBeforeIt) {
  Rar5Encoder encoder(1, kDictionary);
  std::string text = "a text that is long enough to come again";
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = text});
  std::string first = encoder.End();
  encoder.Begin(/*solid=*/true);
  encoder.Add({.contents = text});
  std::string second = encoder.End();
  Rar5Decoder decoder(kDictionary);
  EXPECT_THAT(Unpack(decoder, first, text.size()), IsOkAndHolds(text));
  EXPECT_THAT(Unpack(decoder, second, text.size(), /*solid=*/true),
              IsOkAndHolds(text));
  EXPECT_THAT(Unpack(decoder, "\xFF", 1),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      Unpack(decoder, second, text.size(), /*solid=*/true),
      StatusIs(absl::StatusCode::kDataLoss, HasSubstr("a file before it")));
  // One that is not solid begins anew.
  EXPECT_THAT(Unpack(decoder, first, text.size()), IsOkAndHolds(text));
}

TEST(Rar5DecoderTest, SaysThatThereIsNoMemory) {
  constexpr uint64_t kTooMuch = uint64_t{1} << 60;
  Rar5Decoder decoder(kTooMuch);
  auto refuses = StatusIs(absl::StatusCode::kResourceExhausted,
                          HasSubstr("No memory for a dictionary"));
  EXPECT_THAT(Unpack(decoder, PackedAlone({.contents = "a"}), 1), refuses);
  std::unique_ptr<const Bytes> packed = InMemory("");
  BytesSource source(*packed);
  Decoder state;
  Decoder needed;
  EXPECT_THAT(decoder.Restore(source, state, needed), refuses);
}

// Also if the last block of the one before it is cut.
TEST(Rar5DecoderTest, ASolidFileBeginsWithABlockOfItsOwn) {
  Rar5Encoder encoder(1, kDictionary);
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i * i, " ");
  encoder.Begin(/*solid=*/false);
  encoder.Add({.contents = text});
  std::string first = encoder.End();
  encoder.Begin(/*solid=*/true);
  encoder.Add({.contents = text});
  std::string second = encoder.End();
  Rar5Decoder decoder(kDictionary);
  EXPECT_THAT(Unpack(decoder, first.substr(0, first.size() - 1), 100),
              IsOkAndHolds(text.substr(0, 100)));
  EXPECT_THAT(Unpack(decoder, second, text.size(), /*solid=*/true), IsOk());
}

// A decoder that goes on from a checkpoint in the middle of a file.
TEST(Rar5DecoderTest, SurvivesADamagedState) {
  constexpr size_t kBefore = 70'000;
  constexpr size_t kAfter = 4'000;
  std::string contents;
  for (int i = 0; contents.size() < 90'000; ++i) {
    absl::StrAppend(&contents, i * i, " ");
  }
  // Two that wait, of which one is known only when it is there.
  std::unique_ptr<const Bytes> packed = InMemory(PackedAlone(
      {.contents = contents,
       .filters = {{.lead = 65'000, .length = 10'000, .channels = 3},
                   {.kind = Rar5FilterKind::kArm, .length = 9'000}}}));
  auto read = [](Rar5Decoder &decoder,
                 size_t size) -> absl::StatusOr<std::string> {
    std::string bytes;
    std::vector<uint8_t> buffer(size);
    while (bytes.size() < size) {
      ASSIGN_OR_RETURN(
          size_t count,
          decoder.Read(std::span(buffer).first(size - bytes.size())));
      if (count == 0) return absl::DataLossError("It is too short");
      bytes.append(buffer.begin(),
                   buffer.begin() + static_cast<ptrdiff_t>(count));
    }
    return bytes;
  };
  std::string state;
  std::string needed;
  {
    BytesSource source(*packed);
    Rar5Decoder decoder(kDictionary);
    decoder.Begin(source, contents.size(), false);
    ASSERT_THAT(read(decoder, kBefore), IsOk());
    ASSERT_THAT(decoder.Save(state), IsOk());
    ASSERT_THAT(read(decoder, kAfter), IsOk());
    ASSERT_THAT(decoder.SaveNeeded(needed), IsOk());
  }
  auto go_on =
      [&](std::string_view from_state,
          std::string_view from_needed) -> absl::StatusOr<std::string> {
    BytesSource source(*packed);
    Rar5Decoder decoder(kDictionary);
    Decoder state_decoder = {.left = from_state};
    Decoder needed_decoder = {.left = from_needed};
    RETURN_IF_ERROR(decoder.Restore(source, state_decoder, needed_decoder));
    return read(decoder, kAfter);
  };
  EXPECT_THAT(go_on(state, needed),
              IsOkAndHolds(contents.substr(kBefore, kAfter)));
  size_t step = std::max<size_t>(state.size() / 1'000, 1);
  for (size_t i = 0; i < state.size(); i += i < 1'000 ? 1 : step) {
    for (int bits : {1, 0x80, 0xFF}) {
      std::string damaged = state;
      damaged[i] = static_cast<char>(damaged[i] ^ bits);
      EXPECT_THAT(go_on(damaged, needed).status(), IsOkOrDamage());
    }
  }
  for (size_t i = 0; i < std::min<size_t>(needed.size(), 600); ++i) {
    std::string damaged = needed;
    damaged[i] = static_cast<char>(damaged[i] ^ 0x81);
    EXPECT_THAT(go_on(state, damaged).status(), IsOkOrDamage());
    EXPECT_THAT(go_on(state, needed.substr(0, i)).status(), IsOkOrDamage());
  }
  for (size_t size = 0; size < state.size(); size += step) {
    EXPECT_THAT(go_on(state.substr(0, size), needed), Not(IsOk())) << size;
  }
}

}  // namespace
}  // namespace refold
