// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_split.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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
#include "absl/strings/escaping.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_runs.h"
#include "refold/cd_sector.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

constexpr size_t kData = static_cast<size_t>(CdStream::kData);
constexpr size_t kOther = static_cast<size_t>(CdStream::kOther);
constexpr size_t kSubheaders = static_cast<size_t>(CdStream::kSubheaders);
constexpr size_t kAudio = static_cast<size_t>(CdStream::kAudio);

// Sectors from the address 00:02:00 on.
std::string Sectors(CdSectorKind kind, size_t count, std::mt19937 &random,
                    uint64_t frame = 150) {
  return MakeCdSectors(kind, count, frame, random);
}

absl::StatusOr<std::unique_ptr<const Bytes>> Rebuild(const SplitCd &split) {
  std::vector<std::unique_ptr<const Bytes>> inputs =
      Own(InMemory(split.record));
  for (const std::unique_ptr<const Bytes> &stream : split.streams) {
    if (stream == nullptr) continue;
    // Its bytes and not the stream, which reads them from the image.
    ASSIGN_OR_RETURN(std::string bytes, ReadAll(*stream));
    inputs.push_back(InMemory(bytes));
  }
  return OpenOwning(CdImageFunction(), "", std::move(inputs));
}

// Fails unless the image comes back, whole and in parts, whatever it is.
void ExpectComesBack(const std::string &image, SplitCd &split) {
  // It goes at the end, and the caller asks the streams for no more than their
  // sizes, which don't read it.
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSERT_OK_AND_ASSIGN(split, SplitCdImage(*file));
  EXPECT_EQ(split.sectors, image.size() / kCdSectorBytes);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt, Rebuild(split));
  ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*rebuilt));
  EXPECT_TRUE(read == image);
  std::mt19937 random(3);
  auto read_parts = [&](const Bytes &bytes, std::string_view all) {
    for (int i = 0; i < 200; ++i) {
      size_t begin = random() % (all.size() + 1);
      size_t size = std::min<size_t>(random() % (i % 2 == 0 ? 50 : 20'000),
                                     all.size() - begin);
      std::vector<uint8_t> part(size);
      ASSERT_THAT(bytes.ReadAt(begin, part), IsOk());
      ASSERT_TRUE(
          std::ranges::equal(part, bedrock::BlobOf(all.substr(begin, size))))
          << begin << " " << size;
    }
    uint8_t byte = 0;
    EXPECT_THAT(bytes.ReadAt(all.size(), std::span(&byte, 1)),
                StatusIs(absl::StatusCode::kOutOfRange));
  };
  read_parts(*rebuilt, image);
  for (const std::unique_ptr<const Bytes> &stream : split.streams) {
    if (stream == nullptr) continue;
    ASSERT_OK_AND_ASSIGN(std::string all, ReadAll(*stream));
    read_parts(*stream, all);
  }
}

std::vector<uint64_t> StreamSizes(const SplitCd &split) {
  std::vector<uint64_t> sizes;
  for (const std::unique_ptr<const Bytes> &stream : split.streams) {
    sizes.push_back(stream == nullptr ? 0 : stream->size());
  }
  return sizes;
}

// Any kind after any other, in runs that are shorter and longer than what is
// read at once.
TEST(CdImageSplitTest, EveryKindOfSectorComesBack) {
  std::mt19937 random(1);
  std::string image;
  uint64_t frame = 150;
  for (size_t count : {1U, 40U, 3U, 70U}) {
    for (CdSectorKind kind :
         {CdSectorKind::kMode1, CdSectorKind::kRaw, CdSectorKind::kMode0,
          CdSectorKind::kMode2Form1, CdSectorKind::kMode2Form2,
          CdSectorKind::kMode2, CdSectorKind::kMode2Form2NoEdc}) {
      image += Sectors(kind, count, random, frame);
      frame += count;
    }
  }
  image += "the end";
  SplitCd split;
  ExpectComesBack(image, split);
  constexpr uint64_t kCount = 1 + 40 + 3 + 70;
  EXPECT_EQ(split.audio_sectors, kCount);
  EXPECT_EQ(split.whole_sectors, 0U);
  EXPECT_THAT(StreamSizes(split),
              ElementsAre(kCount * 2 * 2048, kCount * (2 * 2324 + 2336) + 7,
                          kCount * 3 * 4, kCount * 2352));
  // Of 28 runs, each 3 or 4 bytes, as no address jumps.
  EXPECT_LT(split.record.size(), 150U);
}

TEST(CdImageSplitTest, TheDataIsWhatAnIsoOfTheDiscHas) {
  std::mt19937 random(1);
  std::string image = Sectors(CdSectorKind::kMode1, 50, random);
  std::string iso;
  for (size_t i = 0; i < 50; ++i) {
    iso += image.substr(i * kCdSectorBytes + 16, 2048);
  }
  std::unique_ptr<const Bytes> file = InMemory(image);
  ASSERT_OK_AND_ASSIGN(SplitCd split, SplitCdImage(*file));
  EXPECT_THAT(StreamSizes(split), ElementsAre(iso.size(), 0, 0, 0));
  EXPECT_THAT(ReadAll(*split.streams[kData]), IsOkAndHolds(iso));
}

TEST(CdImageSplitTest, WhatBreaksARuleIsKeptWhole) {
  std::mt19937 random(1);
  const std::string good = Sectors(CdSectorKind::kMode1, 5, random);
  constexpr size_t kThird = 2 * kCdSectorBytes;
  // In the minute, the second and the frame: no digit, and too large. Then in
  // the mode, the data and the ECC.
  for (auto [at, byte] : std::vector<std::pair<size_t, uint8_t>>{
           {12, 0x0A},
           {12, 0xA0},
           {13, 0x0F},
           {13, 0x60},
           {14, 0x1A},
           {14, 0x75},
           {15, 0x07},
           {16, static_cast<uint8_t>(good[kThird + 16] ^ 1)},
           {2351, static_cast<uint8_t>(good[kThird + 2351] ^ 1)}}) {
    std::string image = good;
    image[kThird + at] = static_cast<char>(byte);
    SplitCd split;
    ExpectComesBack(image, split);
    EXPECT_EQ(split.whole_sectors, 1U) << at;
    EXPECT_THAT(StreamSizes(split),
                ElementsAre(4 * 2048, kCdSectorBytes, 0, 0));
  }
}

// Two images put together, and one that has a stretch twice.
TEST(CdImageSplitTest, AddressesMayJump) {
  std::mt19937 random(1);
  SplitCd split;
  ExpectComesBack(Sectors(CdSectorKind::kMode1, 5, random, 1000) +
                      Sectors(CdSectorKind::kMode1, 5, random, 150) +
                      Sectors(CdSectorKind::kMode1, 5, random, 150) +
                      Sectors(CdSectorKind::kMode1, 5, random, 449'995) +
                      Sectors(CdSectorKind::kMode1, 5, random, 0),
                  split);
  EXPECT_EQ(split.whole_sectors, 0U);
}

TEST(CdImageSplitTest, AnImageOfAnyLengthComesBack) {
  std::mt19937 random(1);
  std::string image = Sectors(CdSectorKind::kMode1, 2, random);
  for (size_t size : {0U, 1U, 2351U, 2352U, 2353U, 4703U}) {
    SplitCd split;
    ExpectComesBack(image.substr(0, size), split);
  }
}

TEST(CdImageSplitTest, SaysWhatIsAnImage) {
  std::mt19937 random(1);
  std::string image = Sectors(CdSectorKind::kMode1, 2, random);
  auto is_raw = [](std::string_view front) {
    return IsRawCdImage(bedrock::BlobOf(front));
  };
  auto is_plain = [](std::string_view front) {
    return IsPlainCdImage(bedrock::BlobOf(front));
  };
  EXPECT_TRUE(is_raw(image));
  EXPECT_TRUE(is_plain(image));
  EXPECT_TRUE(is_plain(image.substr(0, kCdSectorBytes)));
  EXPECT_TRUE(is_plain(image.substr(0, kCdSectorBytes + 11)));
  EXPECT_FALSE(is_raw(image.substr(0, kCdSectorBytes - 1)));
  EXPECT_FALSE(is_raw(std::string(image.size(), '\0')));
  EXPECT_FALSE(is_plain(std::string(image.size(), '\0')));
  // With subchannel data after each sector.
  std::string with_more = image;
  with_more.insert(kCdSectorBytes, std::string(96, '\0'));
  EXPECT_TRUE(is_raw(with_more));
  EXPECT_FALSE(is_plain(with_more));
}

// Sectors that are silent and those that begin a header, in turn.
class ManyRuns : public Bytes {
 public:
  explicit ManyRuns(uint64_t sectors) : sectors_(sectors) {}
  uint64_t size() const override { return sectors_ * kCdSectorBytes; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    // Only whole sectors are asked for.
    std::ranges::fill(out, uint8_t{0xFF});
    for (uint64_t at = 0; at < out.size(); at += kCdSectorBytes) {
      if ((offset + at) / kCdSectorBytes % 2 == 0) continue;
      std::ranges::copy(kCdSync, out.subspan(at).begin());
    }
    return absl::OkStatus();
  }

 private:
  uint64_t sectors_;
};

// The runs are held in memory, so they have a limit.
TEST(CdImageSplitTest, RefusesAnImageOfTooManyRuns) {
  constexpr uint64_t kMany = uint64_t{1} << 20;
  EXPECT_THAT(SplitCdImage(ManyRuns(kMany)), IsOk());
  EXPECT_THAT(SplitCdImage(ManyRuns(kMany + 1)),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CdImageSplitTest, FindsDamageInTheRecord) {
  std::mt19937 random(1);
  std::unique_ptr<const Bytes> image =
      InMemory(Sectors(CdSectorKind::kMode1, 3, random) +
               Sectors(CdSectorKind::kRaw, 3, random));
  ASSERT_OK_AND_ASSIGN(SplitCd split, SplitCdImage(*image));
  const std::string record = split.record;
  for (size_t i = 0; i < record.size(); ++i) {
    split.record = record;
    split.record[i] ^= 1;
    EXPECT_THAT(Rebuild(split), StatusIs(absl::StatusCode::kDataLoss));
    split.record = record.substr(0, i);
    EXPECT_THAT(Rebuild(split), StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(OpenOwning(CdImageFunction(), "x", Own(InMemory(record))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(CdImageFunction(), "", {}),
              StatusIs(absl::StatusCode::kDataLoss));
  // Longer than any record.
  EXPECT_THAT(OpenOwning(CdImageFunction(), "",
                         Own(std::make_unique<ManyRuns>(1 << 14))),
              StatusIs(absl::StatusCode::kDataLoss));
}

// Damage that the hash does not find, such as that of a program that wrote it.
TEST(CdImageSplitTest, RefusesAWrongRecordWithARightHash) {
  auto open = [](std::string record, size_t stream) {
    AppendHash(record);
    return OpenOwning(CdImageFunction(), "",
                      Own(InMemory(record), InMemory(std::string(stream, 'x'))))
        .status();
  };
  // One run and no bytes after it: 2 sectors of mode 1 from the frame 150.
  ASSERT_THAT(open(std::string("\x01\x00\x13\xAC\x02", 5), 4096), IsOk());
  const std::vector<std::pair<std::string, size_t>> kWrong = {
      {std::string("", 0), 4096},
      {std::string("\x01", 1), 4096},
      {std::string("\x02\x00\x13\xAC\x02", 5), 4096},
      {std::string("\x01\x00\x13", 3), 4096},
      {std::string("\x01\x00\x13\xAC\x02\x00", 6), 4096},
      // An empty run, one of too many sectors, and a frame that is none.
      {std::string("\x01\x00\x03\xAC\x02", 5), 4096},
      {std::string("\x01\x00\xF8\xFF\xFF\xFF\xFF\xFF\xFF\x01", 10), 4096},
      {std::string("\x01\x00\x13\xFF\xFF\x7F", 6), 4096},
      // 2352 bytes after the sectors.
      {std::string("\x01\xB0\x12\x13\xAC\x02", 6), 4096},
      // Too many runs.
      {std::string("\x81\x80\x40\x00", 4), 4096},
      // A stream that is too short, and one too long.
      {std::string("\x01\x00\x13\xAC\x02", 5), 4095},
      {std::string("\x01\x00\x13\xAC\x02", 5), 4097},
      // One that nothing is made of.
      {std::string("\x00\x00", 2), 1},
      // And one that is not there: a sector of form 1 has two.
      {std::string("\x01\x00\x15\xAC\x02", 5), 4096},
  };
  for (const auto &[record, stream] : kWrong) {
    EXPECT_THAT(open(record, stream), StatusIs(absl::StatusCode::kDataLoss))
        << absl::CHexEscape(record) << " " << stream;
  }
}

// What is made of a record may never change: a stored one would be lost.
TEST(CdImageSplitTest, Version1MeansTheSameForever) {
  // 8 runs and 3 bytes: 1 sector of each kind, each its count times 8 and its
  // kind. Mode 1 is at frame 150, form 1 at 449,999 and the last at 0, and the
  // others are where the disc goes on: distances are times 2, less 1 backwards.
  std::string record("\x08\x03\x0B\xAC\x02\x08\x09\x0A\x00\x0C\x00", 11);
  auto append = [&](uint8_t kind, uint64_t from, uint64_t to) {
    record.push_back(static_cast<char>(8 + kind));
    AppendDistance(record, from, to);
  };
  append(5, 155, 449'999);
  append(6, 450'000, 0);
  append(7, 1, 1);
  AppendHash(record);
  const std::string sync("\0\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\0", 12);
  // Its address is none.
  std::string whole = sync + std::string(2340, 'c');
  std::string data = std::string(2048, 'a') + std::string(2048, 'b');
  std::string other = whole + std::string(2336, 'd') + std::string(2324, 'e') +
                      std::string(2324, 'f') + "end";
  std::string subheaders("\0\0\x08\0\0\0\x20\0\0\0\x20\0", 12);
  std::string audio(2352, 'g');
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> image,
      OpenOwning(CdImageFunction(), "",
                 Own(InMemory(record), InMemory(data), InMemory(other),
                     InMemory(subheaders), InMemory(audio))));
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*image));
  ASSERT_EQ(bytes.size(), 8 * kCdSectorBytes + 3);
  auto sector = [&](size_t i) {
    return bytes.substr(i * kCdSectorBytes, kCdSectorBytes);
  };
  EXPECT_EQ(sector(0).substr(0, 2064),
            sync + std::string("\x00\x02\x00\x01", 4) + data.substr(0, 2048));
  EXPECT_EQ(sector(1), audio);
  EXPECT_EQ(sector(2), whole);
  // The two sectors before it had frames too.
  EXPECT_EQ(sector(3), sync + std::string("\x00\x02\x03\x00", 4) +
                           std::string(2336, '\0'));
  EXPECT_EQ(sector(4),
            sync + std::string("\x00\x02\x04\x02", 4) + std::string(2336, 'd'));
  EXPECT_EQ(sector(5).substr(0, 2072),
            sync + "\x99\x59\x74\x02" + subheaders.substr(0, 4) +
                subheaders.substr(0, 4) + std::string(2048, 'b'));
  EXPECT_EQ(sector(6).substr(0, 2348),
            sync + std::string("\0\0\0\x02", 4) + subheaders.substr(4, 4) +
                subheaders.substr(4, 4) + std::string(2324, 'e'));
  EXPECT_NE(sector(6).substr(2348), std::string(4, '\0'));
  EXPECT_EQ(sector(7), sync + std::string("\0\0\x01\x02", 4) +
                           subheaders.substr(8, 4) + subheaders.substr(8, 4) +
                           std::string(2324, 'f') + std::string(4, '\0'));
  EXPECT_EQ(bytes.substr(8 * kCdSectorBytes), "end");
  EXPECT_EQ(CdImageFunction()->version(), 1U);
  EXPECT_EQ(CdImageFunction()->name(), "cd-image");

  // And it is what is written today.
  std::unique_ptr<const Bytes> file = InMemory(bytes);
  ASSERT_OK_AND_ASSIGN(SplitCd split, SplitCdImage(*file));
  EXPECT_EQ(split.record, record);
  EXPECT_THAT(ReadAll(*split.streams[kOther]), IsOkAndHolds(other));
  EXPECT_THAT(ReadAll(*split.streams[kSubheaders]), IsOkAndHolds(subheaders));
  EXPECT_THAT(ReadAll(*split.streams[kAudio]), IsOkAndHolds(audio));
}

}  // namespace
}  // namespace refold
