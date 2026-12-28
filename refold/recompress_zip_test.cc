// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_functions.h"
#include "refold/container_plan.h"
#include "refold/core/bytes.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/object_plan.h"
#include "refold/opened_objects.h"
#include "refold/recompress.h"
#include "refold/scratch.h"
#include "refold/store.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::IsEmpty;

std::string InfoZip(std::span<const ZippedFile> files,
                    std::vector<std::string> switches = {}) {
  return Zip(files, ZipProgram::kInfoZip, switches);
}

std::string ZipOf(std::string_view name, std::string_view contents) {
  return InfoZip(std::array{ZippedFile{.name = std::string(name),
                                       .contents = std::string(contents)}},
                 {"-X"});
}

class RecompressZipTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         bedrock::MakeTempDirectory(testing::TempDir(), "zip"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes,
                                             bool dry_run = false) {
    std::string path = root_ + "/a.zip";
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return RecompressContainer(*store_, path,
                               {.scratch = root_, .dry_run = dry_run});
  }

  // Stores an archive and reads it back.
  void StoreAndRead(std::string_view bytes, StoredContainer &stored) {
    ASSERT_OK_AND_ASSIGN(stored, Recompress(bytes));
    EXPECT_EQ(stored.size, bytes.size());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read,
                         store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*read));
    EXPECT_TRUE(whole == bytes);
    EXPECT_THAT(store_->Verify(stored.id), IsOk());
    // From the middle, of a new reader, which has nothing at hand.
    ASSERT_OK_AND_ASSIGN(read, store_->Get(stored.id));
    ASSERT_OK_AND_ASSIGN(std::string middle,
                         ReadText(*read, bytes.size() / 2, bytes.size() / 4));
    EXPECT_TRUE(middle == bytes.substr(bytes.size() / 2, bytes.size() / 4));
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

absl::StatusOr<std::string> TestFile(std::string_view name) {
  return bedrock::ReadFileToString(TestFilePath(name));
}

TEST_F(RecompressZipTest, AZipOfEachProgramComesBackFromFewerBytes) {
  // 7-Zip's own Deflate takes a larger record, and the members are small.
  for (std::string_view name : {"torrentzip.zip", "info_zip.zip"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_EQ(stored.facts.zips.archives, 1);
    EXPECT_EQ(stored.facts.zips.members, 2);
    EXPECT_EQ(stored.facts.zips.rebuilt_members, 2);
    EXPECT_LT(stored.facts.zips.record_bytes, 1000);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(false));
  }
}

TEST_F(RecompressZipTest, AZipOfEachLevelOfPKZIPComesBackFromFewerBytes) {
  // The text is deflated, and the noise only stored. The more PKZIP searches,
  // the closer it is to zlib, by which each choice of its is foreseen, and the
  // smaller is the record of the others.
  uint64_t last_record = 0;
  for (const auto &[name, record_limit] :
       {std::pair{"pc/PKZIP_X.ZIP", 4'000}, std::pair{"pc/PKZIP_N.ZIP", 8'000},
        std::pair{"pc/PKZIP_F.ZIP", 20'000},
        std::pair{"pc/PKZIP_S.ZIP", 40'000}}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(false));
    const auto &zips = stored.facts.zips;
    EXPECT_EQ(zips.archives, 1);
    EXPECT_EQ(zips.members, 2);
    EXPECT_EQ(zips.rebuilt_members, 1);
    EXPECT_EQ(zips.stored_members, 1);
    EXPECT_EQ(zips.cut_members, 0);
    EXPECT_EQ(zips.damaged_members, 0);
    EXPECT_GT(zips.record_bytes, last_record);
    EXPECT_LT(zips.record_bytes, record_limit);
    last_record = zips.record_bytes;
  }
}

TEST_F(RecompressZipTest, AZipThatPKZIPOnlyStoredComesBackFromFewerBytes) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("pc/PKZIP_0.ZIP"));
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_LT(stored.stored_bytes, stored.size);
  EXPECT_EQ(stored.facts.zips.members, 2);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 0);
  EXPECT_EQ(stored.facts.zips.stored_members, 2);
  EXPECT_EQ(stored.facts.zips.cut_members, 0);
  EXPECT_EQ(stored.facts.zips.damaged_members, 0);
}

TEST_F(RecompressZipTest, AZipOfEachDeflateOfWinZipComesBackFromFewerBytes) {
  // The two fast ones are close to zlib, and the others are not.
  for (const auto &[name, records] :
       {std::pair{"pc/winzip_x.zip", std::pair{30'000, 45'000}},
        std::pair{"pc/winzip_n.zip", std::pair{30'000, 45'000}},
        std::pair{"pc/winzip_f.zip", std::pair{1, 4'000}},
        std::pair{"pc/winzip_s.zip", std::pair{1, 4'000}}}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(false));
    const auto &zips = stored.facts.zips;
    EXPECT_EQ(zips.archives, 1);
    EXPECT_EQ(zips.members, 2);
    EXPECT_EQ(zips.rebuilt_members, 2);
    EXPECT_EQ(zips.cut_members, 0);
    EXPECT_EQ(zips.damaged_members, 0);
    EXPECT_GE(zips.record_bytes, records.first);
    EXPECT_LE(zips.record_bytes, records.second);
  }
}

TEST_F(RecompressZipTest, AZipThatWinZipOnlyStoredComesBackFromFewerBytes) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("pc/winzip_0.zip"));
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_LT(stored.stored_bytes, stored.size);
  EXPECT_EQ(stored.facts.zips.members, 2);
  EXPECT_EQ(stored.facts.zips.stored_members, 2);
}

TEST_F(RecompressZipTest, WhatWinZipPackedInAnotherWayIsStoredAsItIs) {
  // Deflate64, bzip2, LZMA, PPMd, Zstandard and XZ.
  for (std::string_view name :
       {"pc/winzip_e.zip", "pc/winzip_b.zip", "pc/winzip_l.zip",
        "pc/winzip_p.zip", "pc/winzip_t.zip", "pc/winzip_q.zip"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_EQ(stored.stored_bytes, stored.size);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(true));
    EXPECT_EQ(stored.facts.zips.members, 2);
    EXPECT_EQ(stored.facts.zips.other_members, 2);
  }
}

TEST_F(RecompressZipTest, AZipThatWouldNotBeSmallerIsStoredAsItIs) {
  for (std::string_view name : {"7zip_deflate.zip", "deflate64.zip",
                                "bzip2.zip", "lzma.zip", "encrypted.zip"}) {
    SCOPED_TRACE(name);
    ASSERT_OK_AND_ASSIGN(std::string zip, TestFile(name));
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
    EXPECT_EQ(stored.stored_bytes, stored.size);
    EXPECT_THAT(store_->IsStored(stored.id), IsOkAndHolds(true));
  }
}

TEST_F(RecompressZipTest, ADiscInAZipInAZipIsStoredAsALooseOneIs) {
  ASSERT_OK_AND_ASSIGN(StoredDisc disc,
                       RecompressDisc(*store_, TestFilePath("discs/clone.ccd"),
                                      {.scratch = root_, .dry_run = true}));
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("disc.zip"));
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 3);
  // The record, the headers and the recipes.
  constexpr uint64_t kMore = 4096;
  EXPECT_LT(stored.stored_bytes, disc.stored_bytes + kMore);

  ASSERT_OK_AND_ASSIGN(std::string outer, TestFile("disc_twice.zip"));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(outer, stored));
  EXPECT_EQ(stored.facts.zips.archives, 2);
  // Info-ZIP stores the inner archive.
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 4);
  // The text takes less than 200,000 bytes.
  EXPECT_LT(stored.stored_bytes, disc.stored_bytes + kMore + 200'000);
}

TEST_F(RecompressZipTest, ADryRunSaysTheSameAndStoresNothing) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("disc_twice.zip"));
  ASSERT_OK_AND_ASSIGN(StoredContainer dry, Recompress(zip, /*dry_run=*/true));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(zip));
  EXPECT_EQ(dry.id, stored.id);
  EXPECT_EQ(dry.stored_bytes, stored.stored_bytes);
}

TEST_F(RecompressZipTest, OfACutZipWhatIsThereIsUnpacked) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("info_zip.zip"));
  // The text comes first, and is cut in its middle, or the directory is.
  for (size_t size : {size_t{150'000}, zip.size() - 30}) {
    SCOPED_TRACE(size);
    StoredContainer stored;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip.substr(0, size), stored));
    EXPECT_LT(stored.stored_bytes, stored.size);
    EXPECT_EQ(stored.facts.zips.without_directory, 1);
    EXPECT_EQ(stored.facts.zips.cut_members, size == 150'000 ? 1 : 0);
  }
}

TEST_F(RecompressZipTest, AfterADamagedMemberTheNextIsUnpackedAllTheSame) {
  ASSERT_OK_AND_ASSIGN(std::string zip, TestFile("info_zip.zip"));
  std::mt19937 random(1);
  std::generate_n(zip.begin() + 100'000, 50'000,
                  [&] { return static_cast<char>(random()); });
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.facts.zips.without_directory, 0);
  EXPECT_EQ(stored.facts.zips.cut_members, 1);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 2);
}

// With each bit of its bytes wrong, one at a time, and cut at each place.
TEST_F(RecompressZipTest, WhateverIsDamagedItComesBack) {
  // With sizes behind the members. Info-ZIP stores the zip and what is short.
  const std::string kZip = InfoZip(
      std::array{
          ZippedFile{.name = "a", .contents = "some text, some text, a text"},
          ZippedFile{.name = "b.zip",
                     .contents = ZipOf("c", "text and text and text and a")},
          ZippedFile{.name = "d", .contents = "stored"}},
      {"-X", "-fd"});
  // What it takes is not looked at: it is so small that it is stored as it is.
  // PlanContainer's plan is tried all the same.
  size_t plans = 0;
  auto comes_back = [&](const std::string &bytes) {
    ContainerFacts facts;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, 1 << 20));
    std::unique_ptr<const Bytes> whole = InMemory(bytes);
    ASSERT_OK_AND_ASSIGN(std::optional<ObjectPlan> plan,
                         PlanContainer({.name = "a.zip", .bytes = whole.get()},
                                       Mode::kNormal, *scratch, facts));
    if (!plan.has_value()) return;
    ++plans;
    ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*whole));
    EXPECT_TRUE(plan->Has(id));
    EXPECT_THAT(plan->Try(), IsOk());
  };
  for (size_t i = 0; i < kZip.size() * 8; ++i) {
    SCOPED_TRACE(i);
    std::string bad = kZip;
    bad[i / 8] = static_cast<char>(bad[i / 8] ^ 1 << i % 8);
    ASSERT_NO_FATAL_FAILURE(comes_back(bad));
  }
  // With a wrong signature it may not be taken for a zip.
  EXPECT_GE(plans, kZip.size() * 8 - 8);
  for (size_t size = 0; size <= kZip.size(); ++size) {
    SCOPED_TRACE(size);
    ASSERT_NO_FATAL_FAILURE(comes_back(kZip.substr(0, size)));
  }
}

// Only what an .xz file was made for is packed already.
TEST_F(RecompressZipTest, WhatTheStoreMakesInAnotherWayIsPacked) {
  std::string half;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&half, i, " ");
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, 0));
    ObjectPlan plan(*scratch);
    OpenedObjects &objects = scratch->objects();
    ASSERT_OK_AND_ASSIGN(ObjectId id, plan.Keep(objects.Add(InMemory(half))));
    const std::array kParts = {
        GatheredPart{.input = 0, .offset = 0, .size = half.size()},
        GatheredPart{.input = 0, .offset = 0, .size = half.size()}};
    ASSERT_THAT(plan.Make({.function = scratch->Keep(ShortGatherFunction()),
                           .parameters = ShortGatherParameters(kParts),
                           .inputs = {id}},
                          objects.Add(InMemory(half + half))),
                IsOk());
    ASSERT_THAT(plan.Commit(*store_), IsOk());
  }
  StoredContainer stored;
  StoreAndRead(ZipOf("a.txt", half + half), stored);
  EXPECT_GE(stored.packed_bytes, 2 * half.size());
}

// Members without a byte, bytes in front of the archive, and none of its
// directory.
TEST_F(RecompressZipTest, AStrangeZipComesBack) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i, " ");
  std::string bytes = InfoZip(
      std::array{ZippedFile{.name = "directory/"}, ZippedFile{.name = "empty"},
                 ZippedFile{.name = "a.txt", .contents = text},
                 ZippedFile{.name = "b.txt", .contents = text},
                 ZippedFile{.name = "c.stored", .contents = text}},
      {"-n", ".stored"});
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(bytes, stored));
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 2);
  EXPECT_EQ(stored.facts.zips.damaged_members, 0);
  uint64_t alone = stored.stored_bytes;
  EXPECT_LT(alone, stored.size);
  ASSERT_NO_FATAL_FAILURE(
      StoreAndRead(absl::StrCat("in front", bytes), stored));
  EXPECT_LT(stored.stored_bytes, alone + 100);
  // Without its directory, from the headers alone.
  bytes.resize(bytes.find("PK\x01\x02"));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(bytes, stored));
  EXPECT_EQ(stored.facts.zips.without_directory, 1);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 2);
  EXPECT_EQ(stored.facts.zips.stored_members, 3);
}

// A Deflate stream of the letter a, whose packer took any length and any
// distance: no program does, and nothing can foresee it.
std::string StrangeStream(size_t matches) {
  std::mt19937 random(1);
  std::string stream;
  unsigned bits = 0;
  unsigned count = 0;
  auto put = [&](unsigned value, unsigned size) {
    bits |= value << count;
    for (count += size; count >= 8; count -= 8, bits >>= 8) {
      stream += static_cast<char>(bits & 0xFF);
    }
  };
  // The codes of a block have their highest bit first.
  auto put_code = [&](unsigned code, unsigned size) {
    for (unsigned i = size; i > 0; --i) put(code >> (i - 1) & 1, 1);
  };
  // The last block, with the fixed codes.
  put(1, 1);
  put(1, 2);
  for (int i = 0; i < 300; ++i) put_code(0x30 + 'a', 8);
  for (size_t i = 0; i < matches; ++i) {
    // Lengths of 3 to 10 and distances of 1 to 4, which have no more bits.
    put_code(1 + random() % 8, 7);
    put_code(random() % 4, 5);
  }
  put_code(0, 7);
  put(0, 7);
  return stream;
}

TEST_F(RecompressZipTest, AMemberThatCannotBeForeseenStaysPacked) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i, " ");
  // The second is given up before its end. No program makes such streams.
  FakeZip zip = {.members = {{.name = "a.txt", .contents = text},
                             {.name = "short",
                              .contents = StrangeStream(100'000),
                              .level = {},
                              .method = 8},
                             {.name = "long",
                              .contents = StrangeStream(6'000'000),
                              .level = {},
                              .method = 8},
                             {.name = "b.txt", .contents = text + "b"}}};
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip.Bytes(), stored));
  EXPECT_EQ(stored.facts.zips.unpredictable_members, 2);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 2);
}

// The store itself opens no more than 128.
TEST_F(RecompressZipTest, ManyZipsInsideTakeFewOpenFiles) {
  std::vector<ZippedFile> files;
  for (int i = 0; i < 100; ++i) {
    std::string text;
    for (int j = 0; j < 3000; ++j) absl::StrAppend(&text, i * j * j, " ");
    files.push_back(
        {.name = absl::StrCat(i, ".zip"), .contents = ZipOf("a.txt", text)});
  }
  std::string zip = InfoZip(files);
  constexpr int kOpenFiles = RLIMIT_NOFILE;
  ASSERT_OK_AND_ASSIGN(struct rlimit old_limit,
                       bedrock::syscalls::getrlimit(kOpenFiles));
  ASSERT_THAT(
      bedrock::syscalls::setrlimit(
          kOpenFiles, {.rlim_cur = 170, .rlim_max = old_limit.rlim_max}),
      IsOk());
  StoredContainer stored;
  StoreAndRead(zip, stored);
  ASSERT_THAT(bedrock::syscalls::setrlimit(kOpenFiles, old_limit), IsOk());
  // Those inside are taken as zips, and not packed with the others.
  EXPECT_EQ(stored.facts.zips.archives, 101);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 100);
}

// They are read between all the members: together with those, their block would
// be decoded again and again.
TEST_F(RecompressZipTest, TheHeadersArePackedApart) {
  std::string text;
  for (int i = 0; i < 20'000; ++i) absl::StrAppend(&text, i, " ");
  std::vector<ZippedFile> files;
  for (int i = 0; i < 100; ++i) {
    files.push_back({.name = absl::StrCat("a file ", i), .contents = "short"});
  }
  files.push_back({.name = "a.txt", .contents = text});
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(InfoZip(files), stored));
  // What the zip is gathered from, and what its contents are.
  ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe,
                       store_->FindRecipe(stored.id));
  ASSERT_TRUE(recipe.has_value());
  ASSERT_OK_AND_ASSIGN(recipe, store_->FindRecipe(recipe->inputs.at(0)));
  ASSERT_TRUE(recipe.has_value());
  EXPECT_EQ(recipe->function, "gather");
  int unpacked = 0;
  for (const ObjectId &input : recipe->inputs) {
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> of_input,
                         store_->FindRecipe(input));
    if (of_input.has_value() && of_input->function == "unxz") ++unpacked;
  }
  EXPECT_EQ(unpacked, 2);
}

TEST_F(RecompressZipTest, WhatUnpacksToTooMuchStaysPacked) {
  std::string zeros(4 << 20, '\0');
  std::string zip = InfoZip(std::array{
      ZippedFile{.name = "a", .contents = zeros},
      ZippedFile{.name = "b", .contents = zeros},
      ZippedFile{.name = "c", .contents = zeros},
  });
  std::string path = root_ + "/a.zip";
  ASSERT_THAT(bedrock::WriteStringToFile(path, zip), IsOk());
  ASSERT_OK_AND_ASSIGN(
      StoredContainer stored,
      RecompressContainer(*store_, path,
                          {.scratch = root_, .most_unpacked = 6 << 20}));
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 1);
  EXPECT_EQ(stored.facts.zips.too_long_members, 2);
  EXPECT_THAT(store_->Verify(stored.id), IsOk());
}

TEST_F(RecompressZipTest, ZipsInZipsArePlannedToADepth) {
  std::string zip = "the innermost";
  for (int i = 0; i < 12; ++i) zip = ZipOf("a.zip", zip);
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.facts.zips.archives, 9);
}

TEST_F(RecompressZipTest, OfTwoSheetsOfOneDiscOnlyOneMakesACHD) {
  ASSERT_OK_AND_ASSIGN(std::string image, TestFile("discs/clone.img"));
  ASSERT_OK_AND_ASSIGN(std::string sheet, TestFile("discs/clone.ccd"));
  ASSERT_OK_AND_ASSIGN(std::string subchannel, TestFile("discs/clone.sub"));
  // It says other tracks than the .ccd.
  std::vector<ZippedFile> files = {{.name = "clone.cue",
                                    .contents = "FILE \"clone.img\" BINARY\n"
                                                "TRACK 01 AUDIO\n"
                                                "INDEX 01 00:00:00\n"},
                                   {.name = "clone.img", .contents = image}};
  StoredContainer one;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(InfoZip(files), one));
  files.push_back({.name = "clone.ccd", .contents = sheet});
  files.push_back({.name = "clone.sub", .contents = subchannel});
  StoredContainer two;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(InfoZip(files), two));
  EXPECT_LT(two.stored_bytes, one.stored_bytes + 10'000);
  // The second sheet's image has nothing left to be.
  ASSERT_OK_AND_ASSIGN(ObjectId empty, IdOf(*InMemory("")));
  EXPECT_THAT(store_->FindRecipe(empty), IsOkAndHolds(std::nullopt));
}

// 5 MB that xz can halve with 16 values, and not pack with 256.
std::string Noise(uint32_t values, std::mt19937 &random) {
  std::string bytes(5'000'000, '\0');
  for (char &byte : bytes) byte = static_cast<char>(random() % values);
  return bytes;
}

std::string ZipWith(const std::string &shared, std::string name,
                    std::mt19937 &random) {
  return InfoZip(
      std::array{ZippedFile{.name = "shared", .contents = shared},
                 ZippedFile{.name = "small", .contents = name},
                 ZippedFile{.name = name, .contents = Noise(256, random)}},
      {"-X", "-0"});
}

// Without the file that they share, a zip would take less as it is.
TEST_F(RecompressZipTest, ALargeFileThatTwoArchivesHaveIsStoredOnce) {
  std::mt19937 random(1);
  for (uint32_t values : {16U, 256U}) {
    SCOPED_TRACE(values);
    std::string shared = Noise(values, random);
    StoredContainer first;
    ASSERT_NO_FATAL_FAILURE(StoreAndRead(ZipWith(shared, "a", random), first));
    EXPECT_LT(first.stored_bytes, first.size + first.size / 1000);
    // In a zip of its own, too.
    std::string inner = ZipWith(shared, "b", random);
    for (const std::string &bytes : {inner, ZipOf("b.zip", inner)}) {
      StoredContainer second;
      ASSERT_NO_FATAL_FAILURE(StoreAndRead(bytes, second));
      absl::flat_hash_set<ObjectId> before;
      for (const auto &[id, size] : first.kept) before.insert(id);
      uint64_t added = 0;
      for (const auto &[id, size] : second.kept) {
        if (!before.contains(id)) added += size;
      }
      EXPECT_LT(added, 5'010'000);
    }
  }
}

TEST_F(RecompressZipTest, LargeFilesThatAreNearlyTheSameArePackedTogether) {
  std::mt19937 random(1);
  std::string one = Noise(256, random);
  std::string other = one;
  for (size_t i = 0; i < other.size(); i += 100'000) other[i] ^= 1;
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(
      InfoZip(std::array{ZippedFile{.name = "a", .contents = one},
                         ZippedFile{.name = "b", .contents = other}},
              {"-X", "-0"}),
      stored));
  EXPECT_LT(stored.stored_bytes, one.size() + 100'000);
}

// The files of both zips come to one large object, and only the zips have
// something in common.
TEST_F(RecompressZipTest, SmallFilesDoNotMakeAnArchiveWorthTakingApart) {
  std::mt19937 random(1);
  std::string files = Noise(256, random);
  std::vector<ZippedFile> parts;
  for (size_t i = 0; i < 5; ++i) {
    parts.push_back({.name = absl::StrCat("a", i),
                     .contents = files.substr(i * 1'000'000, 1'000'000)});
  }
  std::string zip = InfoZip(parts, {"-X", "-0"});
  std::ranges::reverse(parts);
  std::string other = InfoZip(parts, {"-X", "-0"});
  StoredContainer stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(zip, stored));
  EXPECT_EQ(stored.stored_bytes, stored.size);
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(
      InfoZip(std::array{ZippedFile{.name = "a.zip", .contents = zip},
                         ZippedFile{.name = "b.zip", .contents = other}},
              {"-X", "-0"}),
      stored));
  EXPECT_LT(stored.stored_bytes, zip.size() + 10'000);
}

TEST_F(RecompressZipTest, AnUpgradeFindsALargeFileThatTwoArchivesHave) {
  std::mt19937 random(1);
  std::string shared = Noise(256, random);
  std::vector<ObjectId> ids;
  for (std::string name : {"a", "b"}) {
    ASSERT_OK_AND_ASSIGN(ids.emplace_back(),
                         store_->Put(*InMemory(ZipWith(shared, name, random))));
    ASSERT_THAT(store_->AddRoot(ids.back()), IsOk());
    // As by a refold that did not look for one.
    ASSERT_THAT(store_->NoteTried(ids.back(), "contents", 6), IsOk());
  }
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &result) {
                if (result.ok()) saved += result->saved - result->added;
                return result.status();
              }),
      IsOk());
  // All but the recipes and hashes of both.
  EXPECT_GT(saved, 4'980'000);
  for (const ObjectId &id : ids) EXPECT_THAT(store_->Verify(id), IsOk());
}

// An archive that would save too little for a new form by itself is taken apart
// too. A file is an object of its own already.
TEST_F(RecompressZipTest, AnUpgradeTakesApartArchivesAndNotLargeFiles) {
  std::mt19937 random(1);
  std::string noise = Noise(256, random);
  std::string zip = InfoZip(
      std::array{
          ZippedFile{.name = "large", .contents = noise},
          ZippedFile{.name = "small", .contents = std::string(4'500, 'a')}},
      {"-X", "-0"});
  for (const auto &[bytes, is_archive] :
       {std::pair(zip, true),
        std::pair(noise + std::string(800, 'a'), false)}) {
    ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(bytes)));
    ASSERT_THAT(store_->AddRoot(id), IsOk());
    ASSERT_THAT(
        Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
                [&](const ObjectId &, const absl::StatusOr<Upgraded> &result) {
                  if (result.ok()) {
                    EXPECT_LT(result->saved, 2'000);
                    EXPECT_EQ(result->saved != 0, is_archive);
                    EXPECT_EQ(result->added, 0);
                  }
                  return result.status();
                }),
        IsOk());
    ASSERT_OK_AND_ASSIGN(std::optional<Recipe> recipe, store_->FindRecipe(id));
    EXPECT_EQ(recipe.has_value(), is_archive);
  }
}

TEST_F(RecompressZipTest, WhatIsNoZipIsRefused) {
  for (std::string_view bytes : {"", "PK", "no zip at all"}) {
    EXPECT_THAT(Recompress(bytes),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

}  // namespace
}  // namespace refold
