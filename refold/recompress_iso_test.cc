// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/cd_sector.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_cd_image.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/real_iso.h"
#include "refold/testonly/real_zip.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Lt;

constexpr size_t kFrames = 40'000;
constexpr uint64_t kWaveBytes = kFrames * 4;
// The noise in it alone has 5.4 bits for each sample. Of the whole wave xz
// makes no less than 11.
constexpr uint64_t kMostStored = kFrames * 2 * 7 / 8;

std::string Wave() {
  return WaveOf(2, 16, SoundBytes(MakeSound({.frames = kFrames})));
}
std::string Text(size_t lines) {
  std::string text;
  for (size_t i = 0; i < lines; ++i) {
    text += "line " + std::to_string(i * i) + "\n";
  }
  return text;
}
std::string Noise(size_t size) {
  std::mt19937 random(1);
  std::string noise(size, '\0');
  for (char &byte : noise) byte = static_cast<char>(random());
  return noise;
}
std::string Disc() {
  return Iso(std::array{
      IsoMember{.name = "SOUND/A.WAV", .contents = Wave()},
      IsoMember{.name = "README.TXT", .contents = Text(500)},
      IsoMember{.name = "TEXT.ZIP",
                .contents = Zip(std::array{ZippedFile{.name = "readme.txt",
                                                      .contents = Text(500)}},
                                ZipProgram::kInfoZip, {"-X"})}});
}

class RecompressIsoTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         bedrock::MakeTempDirectory(testing::TempDir(), "iso"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes) {
    std::string path = root_ + "/file";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path, {.scratch = root_});
  }
  void ExpectHas(const ObjectId &id, std::string_view bytes) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*read));
    EXPECT_TRUE(text == bytes);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressIsoTest, EachFileOfAnImageIsStoredAsALooseOneIs) {
  std::string image = Disc();
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(image));
  EXPECT_THAT(stored.facts.isos.images, Eq(1U));
  EXPECT_THAT(stored.facts.isos.files, Eq(3U));
  EXPECT_THAT(stored.facts.isos.file_bytes, Gt(kWaveBytes));
  EXPECT_THAT(stored.facts.waves.files, Eq(1U));
  EXPECT_THAT(stored.facts.zips.archives, Eq(1U));
  EXPECT_THAT(stored.stored_bytes, Lt(kMostStored));
  ExpectHas(stored.id, image);
}

TEST_F(RecompressIsoTest, AnImageInAnArchiveIsStoredAsALooseOneIs) {
  std::string zip =
      Zip(std::array{ZippedFile{.name = "disc.iso", .contents = Disc()}},
          ZipProgram::kInfoZip, {"-X"});
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(zip));
  EXPECT_THAT(stored.facts.isos.images, Eq(1U));
  EXPECT_THAT(stored.facts.waves.files, Eq(1U));
  EXPECT_THAT(stored.stored_bytes, Lt(kMostStored * 11 / 10));
  ExpectHas(stored.id, zip);
}

// As a firmware update is on many discs. It is noise, so nothing else makes it
// small.
TEST_F(RecompressIsoTest, ALargeFileOfTwoDiscsIsStoredOnce) {
  std::string update = Noise(size_t{5} << 20);
  auto disc = [&](std::string_view text) {
    return Iso(
        std::array{IsoMember{.name = "A.TXT", .contents = std::string(text)},
                   IsoMember{.name = "UPDATE.BIN", .contents = update}});
  };
  std::string one = disc("one");
  std::string other = disc(Text(1'000));
  ASSERT_OK_AND_ASSIGN(StoredContainer first, Recompress(one));
  ASSERT_OK_AND_ASSIGN(StoredContainer second, Recompress(other));
  uint64_t added = 0;
  for (const auto &[id, size] : second.kept) {
    bool is_new = true;
    for (const auto &[old_id, old_size] : first.kept) {
      is_new = is_new && old_id != id;
    }
    if (is_new) added += size;
  }
  EXPECT_THAT(added, Lt(20'000U));
  ExpectHas(first.id, one);
  ExpectHas(second.id, other);
}

// The data of a disc with no sound or film between its files is its image.
TEST_F(RecompressIsoTest, AnImageInTheSectorsOfACdIsStoredAsALooseOneIs) {
  std::string cd = MakeMode1Image(Disc());
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(cd));
  EXPECT_THAT(stored.facts.cds.images, Eq(1U));
  EXPECT_THAT(stored.facts.isos.images, Eq(1U));
  EXPECT_THAT(stored.facts.waves.files, Eq(1U));
  EXPECT_THAT(stored.stored_bytes, Lt(kMostStored));
  ExpectHas(stored.id, cd);
}

// Then the directories say where a file is on the disc, and not in the data.
TEST_F(RecompressIsoTest, FilesAreNotLookedForInDataThatHasGaps) {
  std::string cd = MakeMode1Image(Disc());
  // A sector that is damaged is kept apart from the data, and one after all of
  // the data is in nobody's way.
  for (size_t sector : {size_t{100}, cd.size() / kCdSectorBytes - 1}) {
    std::string damaged = cd;
    size_t place = sector * kCdSectorBytes + 1'000;
    damaged[place] = static_cast<char>(damaged[place] ^ 1);
    ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(damaged));
    EXPECT_THAT(stored.facts.cds.whole_sectors, Eq(1U));
    EXPECT_THAT(stored.facts.isos.images, Eq(sector == 100 ? 0U : 1U));
    ExpectHas(stored.id, damaged);
  }
}

// The larger file is an object of its own, which the smaller ones are not
// packed beside.
TEST_F(RecompressIsoTest, AnImageThatPacksBetterWholeIsPackedWhole) {
  std::string noise = Noise(size_t{5} << 20);
  std::vector<IsoMember> members = {{.name = "ALL.BIN", .contents = noise}};
  for (size_t i = 0; i < 5; ++i) {
    members.push_back({.name = "PART" + std::to_string(i),
                       .contents = noise.substr(i << 20, 1 << 20)});
  }
  std::string image = Iso(members);
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(image));
  EXPECT_THAT(stored.stored_bytes, Lt(noise.size() * 11 / 10));
  ExpectHas(stored.id, image);
}

// The directories may say anything, and the image still comes back.
TEST_F(RecompressIsoTest, ADamagedImageComesBackToo) {
  std::string image = Disc();
  std::mt19937 random(3);
  for (int i = 0; i < 4; ++i) {
    std::string damaged = image;
    // The directories begin a few sectors after the descriptors.
    for (int j = 0; j < 40; ++j) {
      damaged[18 * 2'048 + random() % (12 * 2'048)] =
          static_cast<char>(random());
    }
    ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(damaged));
    ExpectHas(stored.id, damaged);
  }
}

TEST_F(RecompressIsoTest, AnUpgradeTakesAnImageApartThatIsStoredWhole) {
  std::string image = Disc();
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(image)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // The last refold that did not know of it looked here.
  ASSERT_THAT(store_->NoteTried(id, "contents", 12), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  EXPECT_THAT(saved, Gt(image.size() - kMostStored));
  ExpectHas(id, image);
}

}  // namespace
}  // namespace refold
