// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_tar.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_sounds.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Gt;
using ::testing::Lt;

// Lines that are like each other. LZMA packs them to clearly less than Deflate.
std::string Text(size_t lines, uint32_t seed = 1) {
  std::string text;
  for (size_t i = 0; i < lines; ++i) {
    seed = seed * 1'103'515'245 + 12'345;
    absl::StrAppend(&text, "line ", i, " has the number ", seed >> 20, "\n");
  }
  return text;
}

std::string Gzip(std::string_view contents) {
  return Compressed(contents, "gzip");
}

std::string Noise(size_t size) {
  std::string noise;
  uint64_t state = 1;
  while (noise.size() < size) {
    state = state * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
    noise += static_cast<char>(state >> 56);
  }
  return noise;
}

// As a PDF has text. No program that makes a PDF is among the test tools; the
// streams are zlib's.
std::string FakePdf(size_t pages) {
  std::string file = "%PDF-1.5\n";
  for (size_t i = 0; i < pages; ++i) {
    std::string text = Text(200, static_cast<uint32_t>(i + 1));
    uint32_t a = 1;
    uint32_t b = 0;
    for (char c : text) {
      a = (a + static_cast<uint8_t>(c)) % 65'521;
      b = (b + a) % 65'521;
    }
    uint32_t sum = b << 16 | a;
    std::string stream = absl::StrCat("\x78\x9C", ZlibDeflate(text, 6));
    for (int shift = 24; shift >= 0; shift -= 8) {
      stream += static_cast<char>(sum >> shift);
    }
    absl::StrAppend(&file, i + 1, " 0 obj\n<</Length ", stream.size(),
                    "/Filter/FlateDecode>>\nstream\n", stream,
                    "\nendstream\nendobj\n");
  }
  return file;
}

class RecompressDeflateTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "deflate"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(
      std::string_view bytes, std::optional<uint64_t> most_unpacked = {}) {
    std::string path = root_ + "/file.gz";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(
        *store_, path, {.scratch = root_, .most_unpacked = most_unpacked});
  }

  // Stores a file, reads it back, and returns what is stored.
  absl::StatusOr<uint64_t> StoredBytes(
      std::string_view bytes, std::optional<uint64_t> most_unpacked = {}) {
    ASSIGN_OR_RETURN(StoredContainer stored, Recompress(bytes, most_unpacked));
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> read, store_->Get(stored.id));
    ASSIGN_OR_RETURN(std::string all, ReadAll(*read));
    EXPECT_TRUE(all == bytes);
    // From the middle, of a new reader, which has nothing at hand.
    ASSIGN_OR_RETURN(read, store_->Get(stored.id));
    ASSIGN_OR_RETURN(std::string middle, ReadText(*read, bytes.size() / 2, 9));
    EXPECT_TRUE(middle == bytes.substr(bytes.size() / 2, 9));
    return stored.stored_bytes;
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressDeflateTest, ATarGzTakesAboutWhatItsFilesDo) {
  std::string tar = Tar(std::array{
      TarMember{.name = "a.txt", .contents = Text(20'000)},
      TarMember{.name = "b.txt", .contents = Text(20'000, 2)},
  });
  std::string xz = Compressed(tar, "xz");
  std::string file = Gzip(tar);
  ASSERT_GT(file.size(), xz.size() * 5 / 4);
  EXPECT_THAT(StoredBytes(file), IsOkAndHolds(Lt(xz.size() * 21 / 20)));
}

TEST_F(RecompressDeflateTest, SoDoManyStreamsInOneFile) {
  std::string file = FakePdf(40);
  // Their texts are like each other, which each stream alone does not see.
  EXPECT_THAT(StoredBytes(file), IsOkAndHolds(Lt(file.size() * 3 / 4)));
}

TEST_F(RecompressDeflateTest, SoDoesAPicture) {
  ASSERT_OK_AND_ASSIGN(std::string png, bedrock::ReadFileToString(
                                            "refold/testonly/picture.png"));
  EXPECT_THAT(StoredBytes(png), IsOkAndHolds(Lt(png.size() * 9 / 10)));
}

TEST_F(RecompressDeflateTest, SoDoFilesInAnArchiveTogether) {
  // As small files they are planned together, with the zip's headers.
  std::vector<ZippedFile> files;
  size_t alone = 0;
  for (uint32_t i = 0; i < 20; ++i) {
    std::string gzip = Gzip(Text(300, i));
    alone += gzip.size();
    files.push_back(
        {.name = absl::StrCat(i, ".txt.gz"), .contents = std::move(gzip)});
  }
  EXPECT_THAT(StoredBytes(Zip(files, ZipProgram::kInfoZip, {"-X"})),
              IsOkAndHolds(Lt(alone * 4 / 5)));
}

TEST_F(RecompressDeflateTest, WhatIsInAStreamIsPlannedByWhatItIs) {
  std::string jpeg = MakeJpeg({.width = 640, .height = 480});
  std::string file = Gzip(jpeg);
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(file));
  EXPECT_EQ(stored.facts.jpegs.pictures, 1);
  EXPECT_THAT(stored.stored_bytes, Lt(file.size() * 4 / 5));
}

TEST_F(RecompressDeflateTest, SoundBesideAStreamIsStoredInLessToo) {
  ASSERT_OK_AND_ASSIGN(std::string adx, ReadTestAdx(1));
  std::string gzip = Gzip(Text(20'000));
  ASSERT_OK_AND_ASSIGN(uint64_t of_sound, StoredBytes(adx));
  ASSERT_OK_AND_ASSIGN(uint64_t of_stream, StoredBytes(gzip));
  // The table of parts and their recipes take some bytes.
  EXPECT_THAT(StoredBytes(absl::StrCat("a", gzip, adx, gzip, adx)),
              IsOkAndHolds(Lt((of_sound + of_stream) * 21 / 20)));
}

TEST_F(RecompressDeflateTest, StreamsInStreamsEndSomewhere) {
  std::string text = Text(20'000);
  std::string file = text;
  for (int i = 0; i < 2; ++i) file = Gzip(file);
  EXPECT_THAT(StoredBytes(file), IsOkAndHolds(Lt(file.size() * 4 / 5)));
  for (int i = 0; i < 20; ++i) file = Gzip(file);
  EXPECT_THAT(StoredBytes(file), IsOkAndHolds(Lt(file.size() + 1)));
}

// Each read of the outer stream would make a lot of the inner one again.
TEST_F(RecompressDeflateTest, InsideAnotherOneThatUnpacksToMuchMoreStays) {
  std::string file;
  for (uint64_t i = 0; i < 4'000; ++i) {
    absl::StrAppend(&file, i * 2'654'435'761 % 1'000'003,
                    std::string(400, 'a'));
  }
  std::string gzip = Gzip(file);
  ASSERT_GT(file.size(), 9 * gzip.size());
  ASSERT_OK_AND_ASSIGN(uint64_t alone, StoredBytes(gzip));
  EXPECT_THAT(alone, Lt(gzip.size() * 9 / 10));
  std::string outer = Gzip(gzip);
  EXPECT_THAT(StoredBytes(outer), IsOkAndHolds(Gt(outer.size() * 19 / 20)));
  std::string zip = Zip(
      std::array{ZippedFile{.name = "a.gz", .contents = gzip + Text(10'000)}},
      ZipProgram::kInfoZip, {"-X"});
  EXPECT_THAT(StoredBytes(zip), IsOkAndHolds(Gt(gzip.size() * 19 / 20)));
}

// It unpacks to 26 times its size.
absl::StatusOr<std::string> Picture() {
  return bedrock::ReadFileToString("refold/testonly/picture.png");
}

TEST_F(RecompressDeflateTest, SoItDoesBesideAPhotoInThere) {
  ASSERT_OK_AND_ASSIGN(std::string png, Picture());
  std::string jpeg = MakeJpeg({.width = 640, .height = 480});
  ASSERT_OK_AND_ASSIGN(uint64_t of_jpeg, StoredBytes(jpeg));
  EXPECT_THAT(StoredBytes(jpeg + png),
              IsOkAndHolds(Lt(of_jpeg + png.size() * 9 / 10)));
  EXPECT_THAT(StoredBytes(Gzip(jpeg + png)),
              IsOkAndHolds(Gt(of_jpeg + png.size() * 19 / 20)));
}

TEST_F(RecompressDeflateTest, SoItDoesInAZipInThere) {
  ASSERT_OK_AND_ASSIGN(std::string png, Picture());
  std::string zip =
      Zip(std::array{ZippedFile{.name = "a.png", .contents = png}},
          ZipProgram::kInfoZip, {"-X", "-0"});
  EXPECT_THAT(StoredBytes(zip), IsOkAndHolds(Lt(png.size() * 9 / 10)));
  EXPECT_THAT(StoredBytes(Gzip(zip)), IsOkAndHolds(Gt(png.size() * 19 / 20)));
}

TEST_F(RecompressDeflateTest, SoItDoesInAnUpgrade) {
  ASSERT_OK_AND_ASSIGN(std::string png, Picture());
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       Recompress(Gzip(Text(1'000) + png)));
  ASSERT_THAT(store_->AddRoot(stored.id), IsOk());
  uint64_t tried = 0;
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                ++tried;
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  EXPECT_THAT(tried, Gt(1U));
  EXPECT_THAT(saved, Lt(png.size() / 20));
}

TEST_F(RecompressDeflateTest, WhatSavesNothingStaysPacked) {
  std::string noise = Gzip(Noise(100'000));
  EXPECT_THAT(StoredBytes(noise), IsOkAndHolds(noise.size()));
  // It would unpack to more than is allowed, so nothing in it is found.
  std::string text = Gzip(Text(20'000));
  EXPECT_THAT(StoredBytes(text, 1000),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(StoredBytes(text), IsOkAndHolds(Lt(text.size() * 8 / 10)));
}

TEST_F(RecompressDeflateTest, OfACutFileWhatCanBeUnpackedIs) {
  std::string file = Gzip(Text(60'000));
  file.resize(file.size() / 2);
  ASSERT_GT(file.size(), size_t{1} << 17);
  EXPECT_THAT(StoredBytes(file), IsOkAndHolds(Lt(file.size() * 4 / 5)));
}

TEST_F(RecompressDeflateTest, AnUpgradeFindsWhatIsStoredWhole) {
  std::string file = Gzip(Text(20'000));
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(file)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // The last refold that did not know of it looked here.
  ASSERT_THAT(store_->NoteTried(id, "contents", 18), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  EXPECT_THAT(saved, Gt(file.size() / 5));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(file));
}

}  // namespace
}  // namespace refold
