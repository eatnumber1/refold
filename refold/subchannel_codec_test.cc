// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/subchannel_codec.h"

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/byte_source.h"
#include "refold/cd_sheet.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/testonly/fake_subchannel.h"
#include "refold/testonly/file_bytes.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;

constexpr size_t kBlockBytes = 16'384 * 96;

absl::StatusOr<std::string> Pack(std::string_view original, uint64_t size) {
  MemoryBytes bytes{std::string(original)};
  BytesSource source(bytes);
  ASSIGN_OR_RETURN(
      bedrock::FileDescriptor out,
      bedrock::syscalls::openat(bedrock::DirFd::kCwd, testing::TempDir(),
                                O_TMPFILE | O_RDWR, 0600));
  ASSIGN_OR_RETURN(uint64_t written, WriteSubchannel(source, size, out));
  ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> packed, BytesOf(out));
  EXPECT_EQ(packed->size(), written);
  return ReadAll(*packed);
}

absl::StatusOr<std::string> ReadFrom(SubchannelReader &reader, uint64_t offset,
                                     size_t size) {
  std::vector<uint8_t> bytes(size);
  RETURN_IF_ERROR(reader.Read(offset, bytes));
  return std::string(bytes.begin(), bytes.end());
}

// Tracks of 12,000 sectors with gaps of 150 before them.
std::string Disc(size_t tracks) {
  CdSheet sheet;
  for (uint32_t i = 0; i < tracks; ++i) {
    uint64_t start = uint64_t{i} * 12'000;
    std::vector<CdSheet::Index> indexes = {{.number = 1, .sector = start}};
    if (i != 0) indexes.insert(indexes.begin(), {.sector = start - 150});
    sheet.tracks.push_back({.number = i + 1,
                            .type = i == 0 ? CdSheet::TrackType::kMode1
                                           : CdSheet::TrackType::kAudio,
                            .indexes = indexes});
  }
  std::mt19937 random(7);
  return FakeSubchannel(sheet, tracks * 12'000, random);
}

std::string Noise(size_t size) {
  std::mt19937 random(8);
  std::string noise(size, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

TEST(SubchannelCodecTest, ADiscComesBackFromAlmostNothing) {
  std::string disc = Disc(4);
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(disc, disc.size()));
  // 960 sectors have an error, which takes a place and a value.
  EXPECT_LT(packed.size(), 960 * 6);

  std::unique_ptr<const Bytes> file = InMemory(packed);
  ASSERT_OK_AND_ASSIGN(SubchannelReader reader, SubchannelReader::Open(*file));
  ASSERT_EQ(reader.size(), disc.size());
  ASSERT_OK_AND_ASSIGN(std::string read, ReadFrom(reader, 0, disc.size()));
  EXPECT_TRUE(read == disc);
  std::mt19937 random(9);
  for (int i = 0; i < 20; ++i) {
    size_t offset = random() % disc.size();
    size_t size = std::min<size_t>(random() % 1000, disc.size() - offset);
    ASSERT_OK_AND_ASSIGN(read, ReadFrom(reader, offset, size));
    ASSERT_TRUE(read == disc.substr(offset, size)) << size << " at " << offset;
  }
  EXPECT_THAT(ReadFrom(reader, disc.size() - 1, 2),
              StatusIs(absl::StatusCode::kOutOfRange));
}

// Stored files have to stay readable, so never change these bytes: what cannot
// read them is another version.
TEST(SubchannelCodecTest, Version1IsStillRead) {
  CdSheet sheet;
  sheet.tracks = {
      {.number = 1,
       .type = CdSheet::TrackType::kMode1,
       .indexes = {{.number = 1}}},
      {.number = 2, .indexes = {{.sector = 40}, {.number = 1, .sector = 70}}}};
  std::mt19937 random(7);
  std::string disc = FakeSubchannel(sheet, 120, random);
  std::string packed;
  ASSERT_TRUE(absl::HexStringToBytes(
      "5246535542434801002d00000000000080000000975af79e00006eddb45ce791"
      "c6759b8456c85a3ffcb916de4782cc8faa425554480e0831c24c280bba9569f6"
      "08f8b49b3916340724dc1eca9a23f2fbdd29c75c163c61e4661cb3edb15e436b"
      "1c5b33be1a4bf1e196e87f4f024fd05b79733f8aafcde075cffc125df5243d68"
      "c8d6d8b3fef6b90a5bc1f38256765c7e43d1f240",
      &packed));
  std::unique_ptr<const Bytes> file = InMemory(packed);
  ASSERT_OK_AND_ASSIGN(SubchannelReader reader, SubchannelReader::Open(*file));
  ASSERT_EQ(reader.size(), disc.size());
  ASSERT_OK_AND_ASSIGN(std::string read, ReadFrom(reader, 0, disc.size()));
  EXPECT_TRUE(read == disc);

  // Two blocks, the second of which is not made smaller and has a rest after
  // its last whole sector.
  std::string blocks = std::string(kBlockBytes, '\0') + Noise(100);
  ASSERT_TRUE(absl::HexStringToBytes(
      "524653554243480164001800000000001801000069000000e15e2cac0000707d"
      "fdffae90a14013bd53369db418636ba1ee71f7e68d7b7d65f9d6317d20983008"
      "d0aa6374590fa52bc9eadde279087cdea89a585521a4d174b2877e7146710823"
      "016d1357344f1e9fbeae7c311a9fb78d316e709ea7235fec28cb85d195988a7e"
      "2a91f22775f719c006984d98fdd8afd5900fc42553f8f591363105a5b0ee6fc1"
      "704d470cd19111aaad601dbaceb127185c5986e9665258bee976ac59e4e55b05"
      "08f9c7daadfcfb522b74cd1e5b2042f9dd533df82964093b80cb2a6cdfb53bf0"
      "c4bd2e5faa0f3e4b664290130eff1093f8717859f80bcdff9528460fa9fc7cde"
      "fb9a302e56c08f85f38381c065c42553f8f591363105a5b0ee6fc1704d470cd1"
      "9111aaad601dbaceb12714fe03650000914643af00c354f16985da885368bf30"
      "6d553cb173ca9b6c0d893d8f5d623b120e665db80933c4b535473baa699a4266"
      "09e57dee516b0fdc5beb3f561f14ad15c8dc1cdf2f8a4087ad02a6c7df247b78"
      "d9bc665bc4256bc2d22636d6a77a2e69865fa049e2077e89e2",
      &packed));
  file = InMemory(packed);
  ASSERT_OK_AND_ASSIGN(reader, SubchannelReader::Open(*file));
  ASSERT_EQ(reader.size(), blocks.size());
  ASSERT_OK_AND_ASSIGN(read, ReadFrom(reader, 0, blocks.size()));
  EXPECT_TRUE(read == blocks);
}

TEST(SubchannelCodecTest, AnythingComesBack) {
  std::string noise = Noise(2 * kBlockBytes + 100);
  for (size_t size : {size_t{0}, size_t{1}, size_t{95}, size_t{96}, size_t{97},
                      kBlockBytes - 1, kBlockBytes, kBlockBytes + 1,
                      kBlockBytes + 96, 2 * kBlockBytes + 95}) {
    std::string original = noise.substr(0, size);
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(original, size));
    // The header, and what each block and sector has beside its bytes.
    EXPECT_LE(packed.size(), size + 16 + 3 * 8 + size / 96);
    std::unique_ptr<const Bytes> file = InMemory(packed);
    ASSERT_OK_AND_ASSIGN(SubchannelReader reader,
                         SubchannelReader::Open(*file));
    ASSERT_EQ(reader.size(), size);
    ASSERT_OK_AND_ASSIGN(std::string read, ReadFrom(reader, 0, size));
    EXPECT_TRUE(read == original) << size;
  }
}

TEST(SubchannelCodecTest, TheOriginalMustBeAsLongAsWasSaid) {
  for (uint64_t size : {uint64_t{0}, uint64_t{99}, uint64_t{101}}) {
    EXPECT_THAT(Pack(std::string(100, 'a'), size),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

// No change of one byte goes unnoticed.
TEST(SubchannelCodecTest, DamageIsReported) {
  std::string disc = Disc(1).substr(0, 600 * 96);
  ASSERT_OK_AND_ASSIGN(std::string whole, Pack(disc, disc.size()));
  for (size_t i = 0; i < whole.size(); ++i) {
    std::string damaged = whole;
    damaged[i] ^= 0x11;
    std::unique_ptr<const Bytes> file = InMemory(damaged);
    absl::StatusOr<SubchannelReader> reader = SubchannelReader::Open(*file);
    if (!reader.ok()) {
      EXPECT_THAT(reader.status().code(),
                  ::testing::AnyOf(absl::StatusCode::kInvalidArgument,
                                   absl::StatusCode::kUnimplemented,
                                   absl::StatusCode::kDataLoss))
          << "byte " << i;
      continue;
    }
    EXPECT_FALSE(ReadFrom(*reader, 0, reader->size()).ok()) << "byte " << i;
  }
  for (size_t size : {size_t{0}, size_t{15}, whole.size() - 1}) {
    EXPECT_FALSE(SubchannelReader::Open(*InMemory(whole.substr(0, size))).ok());
  }
  EXPECT_THAT(SubchannelReader::Open(*InMemory(whole + "a")),
              StatusIs(absl::StatusCode::kDataLoss));
  whole[7] = '\2';
  EXPECT_THAT(SubchannelReader::Open(*InMemory(whole)),
              StatusIs(absl::StatusCode::kUnimplemented));
}

}  // namespace
}  // namespace refold
