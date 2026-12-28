// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gcz.h"

#include <algorithm>
#include <array>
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

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/opened_objects.h"
#include "zlib.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr size_t kBlock = 32768;

// Blocks of 128 bytes: packed with level 6 but for the second one, which is
// kept, and the third one, which is stored. The record is without its hash.
constexpr std::string_view kOldRecord =
    "01c00bb100000000fe000000000000000202000000000000800000000500000006cc0000"
    "001200000001020000e800000034000000a51077a204030201c02789ef73152f4fd40305"
    "22";
constexpr std::string_view kOldGcz =
    "01c00bb100000000fe000000000000000202000000000000800000000500000000000000"
    "0000000033000000000000003700000000000080b700000000000000f100000000000000"
    "a51077a204030201c02789ef73152f4fd4030522789c3350282e2c4d2c4a2dd651304430"
    "4d104c4b24056608b69129826d8c246e82a4de0cc9180b24d30d0d0ce01c00838029876b"
    "657074732c2034343120737175617265732c2034383420737175617265732c2035323920"
    "737175617265732c2035373620737175617265732c2036323520737175617265732c2036"
    "373620737175617265732c2037323920737175617265732c203738342073717561726573"
    "2c2038343120737175617265732c203930302073717561789c2b4a2dd651b0343354282e"
    "2c4d2c02710c0d8c4c90791696483c435333249e91912932cf1259ced80c599f8909b299"
    "a64670fb00cd382746789cd35160185000002660004d20616e64206166746572";

// Made by nod's own program, from the .iso of the same name.
std::string ReadDisc(std::string_view name) {
  return ValueOrFailure(bedrock::ReadFileToString(
      absl::StrCat("refold/testonly/gamecube/", name)));
}

// It reads the image and `rest`, which may be null.
absl::StatusOr<std::unique_ptr<const Bytes>> Rebuild(
    const Bytes &image, std::string_view record,
    const Bytes *absl_nullable rest) {
  OpenedObjects own;
  std::vector<const Bytes *absl_nonnull> inputs = {&image,
                                                   &own.Add(InMemory(record))};
  if (rest != nullptr) inputs.push_back(rest);
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file,
                   GczFunction()->Open("", inputs));
  return OpenedObjects::Join(std::move(file), std::move(own));
}

// Fails unless the file comes back from what is made of it.
void ExpectComesBack(const std::string &gcz, uint64_t rest_blocks) {
  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, *image));
  EXPECT_EQ(split.rest_blocks, rest_blocks);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(*image, split.record, split.rest.get()));
  ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*rebuilt));
  EXPECT_TRUE(read == gcz);
}

uint64_t NumberAt(std::string_view bytes, size_t at, size_t size) {
  uint64_t number = 0;
  for (size_t i = size; i > 0; --i) {
    number = (number << 8) | static_cast<uint8_t>(bytes[at + i - 1]);
  }
  return number;
}

class GczTest : public testing::TestWithParam<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Discs, GczTest,
                         testing::Values("moved", "padded", "wiped"));

TEST_P(GczTest, HasTheImage) {
  std::unique_ptr<const Bytes> file =
      InMemory(ReadDisc(absl::StrCat(GetParam(), ".gcz")));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*image));
  EXPECT_TRUE(read == ReadDisc(absl::StrCat(GetParam(), ".iso")));
}

TEST_P(GczTest, ComesBackWithoutAnyPackedByte) {
  ExpectComesBack(ReadDisc(absl::StrCat(GetParam(), ".gcz")), 0);
}

TEST(GczFunctionTest, ReadsTheSameFromAnyPlace) {
  std::string gcz = ReadDisc("wiped.gcz");
  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, *image));
  EXPECT_EQ(split.rest, nullptr);
  // 8 bytes for each block.
  EXPECT_LT(split.record.size(), 8 * split.blocks + 100);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(*image, split.record, nullptr));
  std::mt19937 random(3);
  for (int i = 0; i < 200; ++i) {
    size_t at = random() % gcz.size();
    size_t count = std::min<size_t>(random() % 100'000, gcz.size() - at);
    EXPECT_THAT(ReadText(*rebuilt, at, count),
                IsOkAndHolds(gcz.substr(at, count)));
  }
  EXPECT_THAT(ReadText(*rebuilt, gcz.size(), 0), IsOkAndHolds(""));
  EXPECT_THAT(ReadText(*rebuilt, gcz.size(), 1),
              StatusIs(absl::StatusCode::kOutOfRange));
}

void PutNumber(std::string &bytes, size_t at, size_t size, uint64_t number) {
  for (size_t i = 0; i < size; ++i) {
    bytes[at + i] = static_cast<char>(number & 0xFF);
    number >>= 8;
  }
}

// A stand-in for Dolphin's writer, which has one level only, as nod's has:
// nothing says that no other program used another.
std::string PackGcz(std::string image, size_t block_bytes, int level) {
  size_t blocks = (image.size() + block_bytes - 1) / block_bytes;
  std::string gcz(32 + 12 * blocks, '\0');
  PutNumber(gcz, 0, 4, 0xB10BC001);
  PutNumber(gcz, 16, 8, image.size());
  PutNumber(gcz, 24, 4, block_bytes);
  PutNumber(gcz, 28, 4, blocks);
  image.resize(blocks * block_bytes);
  size_t data_at = gcz.size();
  for (size_t i = 0; i < blocks; ++i) {
    std::vector<Bytef> packed(compressBound(block_bytes));
    uLongf size = packed.size();
    std::string_view block =
        std::string_view(image).substr(i * block_bytes, block_bytes);
    EXPECT_EQ(compress2(packed.data(), &size, bedrock::BlobOf(block).data(),
                        block.size(), level),
              Z_OK);
    PutNumber(gcz, 32 + 8 * i, 8, gcz.size() - data_at);
    PutNumber(gcz, 32 + 8 * blocks + 4 * i, 4,
              adler32(1, packed.data(), static_cast<uInt>(size)));
    gcz.append(packed.begin(),
               packed.begin() + static_cast<std::ptrdiff_t>(size));
  }
  PutNumber(gcz, 8, 8, gcz.size() - data_at);
  return gcz;
}

TEST(GczFunctionTest, FindsTheLevel) {
  std::string image = ReadDisc("moved.iso");
  for (int level : {1, 5, 6, 9}) {
    ExpectComesBack(PackGcz(image, 16384, level), 0);
  }
}

TEST(GczFunctionTest, SaysWhereItsPartsAre) {
  std::string gcz;
  ASSERT_TRUE(absl::HexStringToBytes(kOldGcz, &gcz));
  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, *image));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(*image, split.record, split.rest.get()));
  // The header and the tables, five blocks, and what is after them.
  EXPECT_THAT(rebuilt->PartsFrom(0, 100),
              IsOkAndHolds(ElementsAre(0, 92, 143, 147, 275, 333, 346, 356)));
  EXPECT_THAT(rebuilt->PartsFrom(146, 2),
              IsOkAndHolds(ElementsAre(143, 147, 275)));
  EXPECT_THAT(rebuilt->PartsFrom(346, 9), IsOkAndHolds(ElementsAre(346, 356)));
  EXPECT_THAT(rebuilt->PartsFrom(356, 9), IsOkAndHolds(IsEmpty()));
}

// What is made of a record may never change: a stored one would be lost. The
// bytes were packed once, by Python's zlib on 2026-12-27, and are never packed
// again. If this
// fails after a new zlib, the old one has to stay for this version.
TEST(GczFunctionTest, Version1MeansTheSameForever) {
  EXPECT_EQ(GczFunction()->version(), 1U);
  EXPECT_EQ(GczFunction()->name(), "gcz");
  std::string image;
  for (int i = 0; i < 40; ++i) absl::StrAppend(&image, i * i, " squares, ");
  std::string record;
  ASSERT_TRUE(absl::HexStringToBytes(kOldRecord, &record));
  AppendHash(record);
  std::string gcz;
  ASSERT_TRUE(absl::HexStringToBytes(kOldGcz, &gcz));
  std::unique_ptr<const Bytes> unpacked = InMemory(image);
  std::unique_ptr<const Bytes> rest = InMemory("kept and after");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(*unpacked, record, rest.get()));
  EXPECT_THAT(ReadAll(*rebuilt), IsOkAndHolds(gcz));
}

TEST(GczDamageTest, ABlockThatDoesNotUnpackIsZerosInTheImage) {
  std::string gcz = PackGcz(ReadDisc("moved.iso"), kBlock, 9);
  size_t data_at = 32 + 12 * static_cast<size_t>(NumberAt(gcz, 28, 4));
  // Near the end of the second block, so that much of it does unpack.
  gcz[data_at + NumberAt(gcz, 32 + 16, 8) - 3] ^= 1;
  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*image));
  std::string expected = ReadDisc("moved.iso");
  expected.replace(kBlock, kBlock, std::string(kBlock, '\0'));
  EXPECT_TRUE(read == expected);
  ExpectComesBack(gcz, 1);
}

// A few bytes may not say that they are an image of any size, which would take
// hours to pack.
TEST(GczDamageTest, RefusesAnImageThatTheFileIsTooShortFor) {
  std::string gcz(32 + 12, '\0');
  PutNumber(gcz, 0, 4, 0xB10BC001);
  PutNumber(gcz, 8, 8, 100);
  PutNumber(gcz, 16, 8, 4 << 20);
  PutNumber(gcz, 24, 4, 4 << 20);
  PutNumber(gcz, 28, 4, 1);
  gcz += std::string(100, 'x');
  EXPECT_THAT(OpenGczImage(*InMemory(gcz)),
              StatusIs(absl::StatusCode::kInvalidArgument));
  // Zeros are what zlib makes the least of.
  ExpectComesBack(PackGcz(std::string(8 << 20, '\0'), 4 << 20, 9), 0);
}

TEST(GczDamageTest, RefusesATableThatNoProgramWrites) {
  const std::string gcz = PackGcz(ReadDisc("moved.iso"), kBlock, 9);
  uint64_t blocks = NumberAt(gcz, 28, 4);
  uint64_t second = NumberAt(gcz, 40, 8);
  uint64_t third = NumberAt(gcz, 48, 8);
  struct Change {
    size_t at;
    size_t size;
    uint64_t number;
  };
  for (Change change :
       std::vector<Change>{{24, 4, 0},
                           {24, 4, (4 << 20) + 1},
                           {28, 4, 0},
                           {28, 4, blocks + 1},
                           {16, 8, 0},
                           {8, 8, NumberAt(gcz, 8, 8) + 1},
                           // The first block is not at 0, the second is empty,
                           // and it ends before it begins.
                           {32, 8, 1},
                           {40, 8, third},
                           {40, 8, third + 1},
                           {48, 8, second - 1}}) {
    std::string damaged = gcz;
    PutNumber(damaged, change.at, change.size, change.number);
    EXPECT_THAT(OpenGczImage(*InMemory(damaged)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << change.at << " " << change.number;
  }
  // The image of another file.
  EXPECT_THAT(SplitGcz(*InMemory(gcz), *InMemory("short").get()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// Says that it is as long as anything can be, as an object made by a recipe
// may.
class HugeBytes : public Bytes {
 public:
  uint64_t size() const override {
    return std::numeric_limits<uint64_t>::max();
  }
  absl::Status ReadAt(uint64_t /*offset*/,
                      std::span<uint8_t> /*out*/) const override {
    return absl::UnimplementedError("not to be read");
  }
};

// Damage that the hash does not find, such as that of a program that wrote it.
TEST(GczDamageTest, RefusesAWrongRecordWithARightHash) {
  std::string gcz = PackGcz(ReadDisc("moved.iso"), kBlock, 9);
  // The first block is kept.
  gcz[32 + 12 * static_cast<size_t>(NumberAt(gcz, 28, 4)) + 100] ^= 1;
  std::unique_ptr<const Bytes> file = InMemory(gcz);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, *image));
  ASSERT_EQ(split.rest_blocks, 1U);
  std::string_view whole = split.record;
  ASSERT_TRUE(TakeHash(whole));
  const std::string record(whole);
  auto open = [&](std::string changed, const Bytes *absl_nullable rest) {
    AppendHash(changed);
    return Rebuild(*image, changed, rest).status();
  };
  ASSERT_THAT(open(record, split.rest.get()), IsOk());
  EXPECT_THAT(open(record, nullptr), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(open(record, InMemory("short").get()),
              StatusIs(absl::StatusCode::kDataLoss));
  // A file that 64 bits cannot count.
  EXPECT_THAT(open(record, std::make_unique<HugeBytes>().get()),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(open(record + "x", split.rest.get()),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(open(record.substr(0, 20), split.rest.get()),
              StatusIs(absl::StatusCode::kDataLoss));

  struct Change {
    size_t at;
    size_t size;
    uint64_t number;
  };
  uint64_t first = NumberAt(record, 33, 4);
  for (Change change : std::vector<Change>{{0, 4, 1},
                                           {8, 8, NumberAt(record, 8, 8) + 1},
                                           {16, 8, image->size() - 1},
                                           {24, 4, 0},
                                           {28, 4, NumberAt(record, 28, 4) - 1},
                                           {32, 1, 0},
                                           {32, 1, 10},
                                           {33, 4, first + 4}}) {
    std::string damaged = record;
    PutNumber(damaged, change.at, change.size, change.number);
    EXPECT_THAT(open(damaged, split.rest.get()),
                StatusIs(absl::StatusCode::kDataLoss))
        << change.at << " " << change.number;
  }
  // A block in the rest that a read would take a gigabyte of memory for, and
  // one that is empty, with a header that agrees.
  uint64_t packed = NumberAt(record, 8, 8);
  for (uint64_t size : {uint64_t{0}, (uint64_t{8} << 20) + 1}) {
    std::string damaged = record;
    PutNumber(damaged, 33, 4, size * 4 + 2);
    PutNumber(damaged, 8, 8, packed - first / 4 + size);
    EXPECT_THAT(open(damaged, InMemory(std::string(9 << 20, 'x')).get()),
                StatusIs(absl::StatusCode::kDataLoss))
        << size;
  }
  EXPECT_THAT(GczFunction()->Open(
                  "x", std::array{image.get(), InMemory(split.record).get()}),
              StatusIs(absl::StatusCode::kDataLoss));
}

TEST(GczDamageTest, KeepsTheBlocksThatZlibDoesNotMake) {
  std::string gcz = ReadDisc("padded.gcz");
  size_t blocks = static_cast<size_t>(NumberAt(gcz, 28, 4));
  size_t data_at = 32 + 12 * blocks;
  // In a packed block, in a stored one's checksum, and bytes after the end.
  gcz[data_at + 100] ^= 1;
  size_t stored = 0;
  while (NumberAt(gcz, 32 + 8 * stored, 8) >> 63 == 0) ++stored;
  gcz[32 + 8 * blocks + 4 * stored] ^= 1;
  gcz += "more";
  ExpectComesBack(gcz, 2);
}

TEST(GczDamageTest, AnyDamageComesBackOrIsRefused) {
  std::string gcz = ReadDisc("moved.gcz");
  size_t front = 32 + 12 * static_cast<size_t>(NumberAt(gcz, 28, 4));
  std::mt19937 random(4);
  int came_back = 0;
  for (int i = 0; i < 60; ++i) {
    std::string damaged = gcz;
    size_t at = random() % (i % 2 == 0 ? front : gcz.size());
    damaged[at] = static_cast<char>(random() & 0xFF);
    std::unique_ptr<const Bytes> file = InMemory(damaged);
    absl::StatusOr<std::unique_ptr<const Bytes>> image = OpenGczImage(*file);
    if (!image.ok()) {
      EXPECT_THAT(image, StatusIs(absl::StatusCode::kInvalidArgument));
      continue;
    }
    ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, **image));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                         Rebuild(**image, split.record, split.rest.get()));
    ASSERT_OK_AND_ASSIGN(std::string read, ReadAll(*rebuilt));
    EXPECT_TRUE(read == damaged) << at;
    ++came_back;
  }
  EXPECT_GT(came_back, 20);
}

TEST(GczDamageTest, RefusesWhatIsNoGcz) {
  std::string gcz = ReadDisc("moved.gcz");
  for (const std::string &file :
       {std::string(), gcz.substr(0, 31), gcz.substr(0, 1000),
        gcz.substr(0, gcz.size() - 1), std::string(1000, 'x')}) {
    EXPECT_THAT(OpenGczImage(*InMemory(file)),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(GczDamageTest, FindsDamageInTheInputs) {
  std::unique_ptr<const Bytes> file = InMemory(ReadDisc("moved.gcz"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> image, OpenGczImage(*file));
  ASSERT_OK_AND_ASSIGN(SplitGczFile split, SplitGcz(*file, *image));
  for (size_t i = 0; i < split.record.size(); i += 7) {
    std::string damaged = split.record;
    damaged[i] ^= 4;
    EXPECT_THAT(Rebuild(*image, damaged, nullptr),
                StatusIs(absl::StatusCode::kDataLoss));
  }
  EXPECT_THAT(Rebuild(*InMemory("short"), split.record, nullptr),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(GczFunction()->Open("", std::array{std::as_const(image).get()}),
              StatusIs(absl::StatusCode::kDataLoss));
  // Another image: a block that is made of it does not have its checksum.
  std::string other = ReadDisc("moved.iso");
  other[kBlock * 2 + 5] ^= 1;
  std::unique_ptr<const Bytes> of_other = InMemory(other);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> rebuilt,
                       Rebuild(*of_other, split.record, nullptr));
  EXPECT_THAT(ReadAll(*rebuilt), StatusIs(absl::StatusCode::kDataLoss));
}

}  // namespace
}  // namespace refold
