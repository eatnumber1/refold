// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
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
#include "refold/testonly/rar/real_rars.h"
#include "refold/testonly/real_zip.h"
#include "refold/testonly/test_archives.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::SizeIs;

class RecompressRarTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_,
                         bedrock::MakeTempDirectory(testing::TempDir(), "rar"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<StoredRar> Recompress(const std::string &path,
                                       bool dry_run = false) {
    return RecompressRar(*store_, path, {.scratch = root_, .dry_run = dry_run});
  }

  // Stores an archive by one of its files, and reads all of `paths` back.
  void StoreAndRead(const std::string &path, std::span<const std::string> paths,
                    StoredRar &stored) {
    ASSERT_OK_AND_ASSIGN(stored, Recompress(path));
    ASSERT_THAT(stored.volumes, SizeIs(paths.size()));
    uint64_t size = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
      SCOPED_TRACE(paths[i]);
      const StoredFile &volume = stored.volumes[i];
      EXPECT_TRUE(absl::EndsWith(paths[i], absl::StrCat("/", volume.name)))
          << volume.name;
      ASSERT_OK_AND_ASSIGN(std::string bytes,
                           bedrock::ReadFileToString(paths[i]));
      EXPECT_EQ(volume.size, bytes.size());
      size += bytes.size();
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read,
                           store_->Get(volume.id));
      ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*read));
      // Not EXPECT_EQ, which would print megabytes.
      EXPECT_TRUE(whole == bytes);
      EXPECT_THAT(store_->Verify(volume.id), IsOk());
    }
    EXPECT_EQ(stored.size, size);
    ExpectAllIsNeeded();
  }
  void StoreAndRead(const std::string &path, StoredRar &stored) {
    StoreAndRead(path, std::span(&path, 1), stored);
  }

  // A sweep would remove what was stored and not asked for.
  void ExpectAllIsNeeded() {
    ASSERT_OK_AND_ASSIGN(std::vector<Store::Spare> spares, store_->FindSpare());
    for (const Store::Spare &spare : spares) {
      EXPECT_TRUE(spare.is_needed) << spare.id.Hex();
    }
  }

  // Has the store take the plan for an archive, whatever its size, and reads
  // each volume back.
  void CommitAndRead(std::span<const Bytes *absl_nonnull const> volumes) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, uint64_t{1} << 30));
    ContainerFacts facts;
    ASSERT_OK_AND_ASSIGN(
        std::optional<ObjectPlan> plan,
        PlanRarVolumes(volumes, Mode::kNormal, *scratch, facts));
    ASSERT_TRUE(plan.has_value());
    ASSERT_THAT(plan->Try(), IsOk());
    ASSERT_THAT(plan->Commit(*store_), IsOk());
    for (const Bytes *volume : volumes) {
      ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*volume));
      EXPECT_THAT(store_->IsStored(id), IsOkAndHolds(false));
      EXPECT_THAT(store_->Verify(id), IsOk());
      ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*volume));
      // From the middle, of a new reader, which has nothing at hand.
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read, store_->Get(id));
      ASSERT_OK_AND_ASSIGN(std::string middle,
                           ReadText(*read, bytes.size() / 2, bytes.size() / 4));
      EXPECT_TRUE(middle == bytes.substr(bytes.size() / 2, bytes.size() / 4));
      ASSERT_OK_AND_ASSIGN(std::string whole, ReadAll(*read));
      EXPECT_TRUE(whole == bytes);
    }
  }

  // A file with these bytes.
  absl::StatusOr<std::string> Write(std::string_view name,
                                    std::string_view bytes) {
    std::string path = absl::StrCat(root_, "/", name);
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return path;
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

std::string OtherRar(std::string_view name) {
  return TestFilePath(absl::StrCat("rar/", name, "/", name, ".rar"));
}

class RealRarTest : public RecompressRarTest,
                    public testing::WithParamInterface<std::string> {};

TEST_P(RealRarTest, ADryRunSaysTheSame) {
  std::vector<std::string> paths = VolumesOfRealRar(GetParam());
  ASSERT_FALSE(paths.empty());
  // Any volume finds the others.
  const std::string &path = paths[paths.size() / 2];
  ASSERT_OK_AND_ASSIGN(StoredRar dry, Recompress(path, /*dry_run=*/true));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(path, paths, stored));
  EXPECT_EQ(dry.stored_bytes, stored.stored_bytes);
  EXPECT_LE(stored.stored_bytes, stored.size);
  const RarFacts &facts = stored.facts.rars;
  EXPECT_EQ(facts.archives, 1);
  EXPECT_EQ(facts.members, 5);
  bool is_stored = absl::EndsWith(GetParam(), "_m0");
  EXPECT_EQ(facts.rebuilt_members + facts.stored_members, 5);
  EXPECT_GE(is_stored ? facts.stored_members : facts.rebuilt_members, 4);
  EXPECT_LT(facts.record_bytes, stored.size / 10);
}

// Of files that xz packs no better than rar, too.
TEST_P(RealRarTest, ComesBackFromItsContents) {
  OpenedObjects opened;
  std::vector<const Bytes *absl_nonnull> volumes;
  for (const std::string &path : VolumesOfRealRar(GetParam())) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
    volumes.push_back(&opened.Add(InMemory(bytes)));
  }
  ASSERT_NO_FATAL_FAILURE(CommitAndRead(volumes));
}

INSTANTIATE_TEST_SUITE_P(All, RealRarTest, testing::ValuesIn(RealRars()),
                         [](const auto &one) { return one.param; });

TEST_F(RecompressRarTest, VolumesAreFoundByTheirOldNames) {
  std::string path = OtherRar("old_names");
  std::string stem = path.substr(0, path.size() - 3);
  std::vector<std::string> paths = {path};
  for (int i = 0; bedrock::ReadFileToString(absl::StrCat(stem, "r0", i)).ok();
       ++i) {
    paths.push_back(absl::StrCat(stem, "r0", i));
  }
  ASSERT_GE(paths.size(), 3);
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(paths[1], paths, stored));
  EXPECT_GE(stored.facts.rars.rebuilt_members, 4);
}

// In the order of their names, or not.
TEST_F(RecompressRarTest, VolumesInsideAnArchiveArePlannedTogether) {
  std::string old_name = OtherRar("volumes_of_disc_old");
  std::string stem = old_name.substr(0, old_name.size() - 3);
  for (std::vector<std::string> paths :
       {std::vector<std::string>{stem + "r01", stem + "r00", old_name},
        VolumesOfRealRar("volumes_of_disc")}) {
    ASSERT_EQ(paths.size(), 3);
    OpenedObjects opened;
    std::vector<const Bytes *absl_nonnull> volumes;
    std::vector<ZippedFile> files = {{.name = "d/"}};
    for (const std::string &path : paths) {
      ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
      files.push_back(
          {.name = "d/" + path.substr(path.rfind('/') + 1), .contents = bytes});
      volumes.push_back(&opened.Add(InMemory(bytes)));
    }
    if (paths[2] == old_name) std::ranges::reverse(volumes);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, uint64_t{1} << 30));
    ContainerFacts loose;
    ASSERT_OK_AND_ASSIGN(
        std::optional<ObjectPlan> plan,
        PlanRarVolumes(volumes, Mode::kNormal, *scratch, loose));
    ASSERT_TRUE(plan.has_value());

    std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X", "-0"});
    ASSERT_OK_AND_ASSIGN(std::string path, Write("a.zip", zip));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer stored,
        RecompressContainer(*store_, path, {.scratch = root_}));
    EXPECT_EQ(stored.facts.rars.archives, 1);
    EXPECT_EQ(stored.facts.rars.rebuilt_members, loose.rars.rebuilt_members);
    EXPECT_LT(stored.stored_bytes, plan->stored_bytes() + 2'000);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read,
                         store_->Get(stored.id));
    EXPECT_THAT(ReadAll(*read), IsOkAndHolds(zip));
  }
}

// The text goes over both volumes. Alone neither unpacks it, and as PPMd it is
// smaller than what xz makes of it. The zip in the first gains either way.
TEST_F(RecompressRarTest, VolumesInsideAnArchiveAreAloneWhereThatIsSmaller) {
  std::vector<ZippedFile> files;
  uint64_t most = 1000;
  for (char number : {'1', '2'}) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         bedrock::ReadFileToString(TestFilePath(absl::StrCat(
                             "rar/volumes_of_text/volumes_of_text.part",
                             std::string(1, number), ".rar"))));
    files.push_back(
        {.name = absl::StrCat("a.part", std::string(1, number), ".rar"),
         .contents = bytes});
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, uint64_t{1} << 30));
    ContainerFacts facts;
    std::unique_ptr<const Bytes> file = InMemory(bytes);
    const std::array volume = {file.get()};
    ASSERT_OK_AND_ASSIGN(
        std::optional<ObjectPlan> plan,
        PlanRarVolumes(volume, Mode::kNormal, *scratch, facts));
    most += plan.has_value()
                ? std::min<uint64_t>(plan->stored_bytes(), bytes.size())
                : bytes.size();
  }
  std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X", "-0"});
  ASSERT_OK_AND_ASSIGN(std::string zipped, Write("a.zip", zip));
  ASSERT_OK_AND_ASSIGN(
      StoredContainer stored,
      RecompressContainer(*store_, zipped, {.scratch = root_}));
  EXPECT_LT(stored.stored_bytes, most);
  EXPECT_EQ(stored.facts.rars.archives, 2);
  EXPECT_THAT(store_->Verify(stored.id), IsOk());
}

// Alone they would take a little less, and the file could not be shared.
TEST_F(RecompressRarTest, ALargeFileOverVolumesIsAnObjectOfItsOwn) {
  std::vector<ZippedFile> files;
  for (const std::string &path : VolumesOfRealRar("volumes_of_noise")) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
    files.push_back(
        {.name = path.substr(path.rfind('/') + 1), .contents = bytes});
  }
  ASSERT_EQ(files.size(), 2);
  ASSERT_OK_AND_ASSIGN(std::string noise, bedrock::ReadFileToString(
                                              TestFilePath("rar/noise.bin")));
  ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*InMemory(noise)));
  std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X", "-0"});
  ASSERT_OK_AND_ASSIGN(std::string path, Write("a.zip", zip));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       RecompressContainer(*store_, path, {.scratch = root_}));
  EXPECT_THAT(store_->IsStored(id), IsOkAndHolds(true));
  EXPECT_THAT(store_->Verify(stored.id), IsOk());
}

// Each is planned alone, as the others do not follow it.
TEST_F(RecompressRarTest, VolumesInsideAnArchiveMayBeMissing) {
  std::vector<std::string> paths = VolumesOfRealRar("rar_4_20_m3_volumes");
  std::vector<ZippedFile> files;
  for (size_t i : {size_t{0}, size_t{2}}) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         bedrock::ReadFileToString(paths[i]));
    files.push_back(
        {.name = absl::StrCat("a.part", i + 1, ".rar"), .contents = bytes});
  }
  std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X", "-0"});
  ASSERT_OK_AND_ASSIGN(std::string path, Write("a.zip", zip));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                       RecompressContainer(*store_, path, {.scratch = root_}));
  EXPECT_EQ(stored.facts.rars.archives, 2);
  EXPECT_EQ(stored.facts.rars.unreadable_archives, 0);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> read,
                       store_->Get(stored.id));
  EXPECT_THAT(ReadAll(*read), IsOkAndHolds(zip));
}

TEST_F(RecompressRarTest, TheLastVolumeMayHaveNoNumber) {
  std::vector<std::string> paths = VolumesOfRealRar("volumes_without_end");
  ASSERT_GE(paths.size(), 3);
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(paths[1], paths, stored));
  EXPECT_GE(stored.facts.rars.rebuilt_members, 4);
}

TEST_F(RecompressRarTest, OfVolumesThatAreMissing) {
  std::vector<std::string> paths = VolumesOfRealRar("rar_4_20_m3_volumes");
  ASSERT_GE(paths.size(), 4);
  std::vector<std::string> copies;
  auto copy = [&](size_t i) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         bedrock::ReadFileToString(paths[i]));
    ASSERT_OK_AND_ASSIGN(copies.emplace_back(),
                         Write(absl::StrCat("a.part", i + 1, ".rar"), bytes));
  };
  for (size_t i : {size_t{1}, size_t{3}}) ASSERT_NO_FATAL_FAILURE(copy(i));
  EXPECT_THAT(Recompress(copies[0]), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(store_->List(), IsOkAndHolds(IsEmpty()));
  // Only the first and the last are missing.
  ASSERT_NO_FATAL_FAILURE(copy(2));
  std::ranges::sort(copies);
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(copies[0], copies, stored));
  EXPECT_GE(stored.facts.rars.other_members, 1);
}

// None of the others can be unpacked without the first one.
TEST_F(RecompressRarTest, OfASolidOneWithoutItsBeginning) {
  std::vector<std::string> paths =
      VolumesOfRealRar("rar_4_20_m3_solid_volumes");
  ASSERT_GE(paths.size(), 3);
  std::vector<std::string> copies;
  for (size_t i = 1; i < paths.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         bedrock::ReadFileToString(paths[i]));
    ASSERT_OK_AND_ASSIGN(copies.emplace_back(),
                         Write(absl::StrCat("a.part", i + 1, ".rar"), bytes));
  }
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(copies[0], copies, stored));
  const RarFacts &facts = stored.facts.rars;
  EXPECT_GE(facts.members, 2);
  EXPECT_EQ(facts.other_members, facts.members);
}

TEST_F(RecompressRarTest, OfVolumesThatAreDamagedAllAreStoredAsTheyAre) {
  std::vector<std::string> paths = VolumesOfRealRar("rar_4_20_m3_volumes");
  ASSERT_GE(paths.size(), 4);
  for (size_t damaged : {size_t{0}, size_t{2}, paths.size() - 1}) {
    // Cut, or with nothing in it.
    for (bool is_empty : {false, true}) {
      SCOPED_TRACE(absl::StrCat(damaged, is_empty ? " empty" : " cut"));
      std::vector<std::string> copies;
      for (size_t i = 0; i < paths.size(); ++i) {
        ASSERT_OK_AND_ASSIGN(std::string bytes,
                             bedrock::ReadFileToString(paths[i]));
        if (i == damaged) bytes.resize(is_empty ? 0 : bytes.size() / 2);
        // From 8 on, so that some have two digits.
        ASSERT_OK_AND_ASSIGN(
            copies.emplace_back(),
            Write(absl::StrCat("a.part", i + 8, ".rar"), bytes));
      }
      StoredRar stored;
      ASSERT_NO_FATAL_FAILURE(StoreAndRead(copies[1], copies, stored));
      EXPECT_EQ(stored.facts.rars.unreadable_archives, 1);
      EXPECT_EQ(stored.stored_bytes, stored.size);
    }
  }
}

TEST_F(RecompressRarTest, FilesWithoutBytesKeepNoOtherPacked) {
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(OtherRar("with_empty_files"), stored));
  EXPECT_EQ(stored.facts.rars.members, 4);
  EXPECT_EQ(stored.facts.rars.rebuilt_members, 4);
}

// Its members would be found at the end of the rar.
TEST_F(RecompressRarTest, AZipBehindADamagedRarIsNotPlanned) {
  ASSERT_OK_AND_ASSIGN(std::string bytes,
                       bedrock::ReadFileToString(OtherRar("small")));
  bytes.resize(bytes.size() / 2);
  bytes += Zip(std::array{ZippedFile{.name = "a", .contents = "some text"}},
               ZipProgram::kInfoZip, {});
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                       Scratch::Make(root_, 1 << 20));
  ContainerFacts facts;
  std::unique_ptr<const Bytes> file = InMemory(bytes);
  ASSERT_OK_AND_ASSIGN(std::optional<ObjectPlan> plan,
                       PlanContainer({.name = "a.rar", .bytes = file.get()},
                                     Mode::kNormal, *scratch, facts));
  EXPECT_FALSE(plan.has_value());
  EXPECT_EQ(facts.rars.unreadable_archives, 1);
  EXPECT_EQ(facts.zips.archives, 0);
}

TEST_F(RecompressRarTest, ADiscInsideIsStoredAsALooseOneIs) {
  ASSERT_OK_AND_ASSIGN(StoredDisc disc,
                       RecompressDisc(*store_, TestFilePath("discs/clone.ccd"),
                                      {.scratch = root_, .dry_run = true}));
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(OtherRar("disc"), stored));
  EXPECT_EQ(stored.facts.rars.rebuilt_members, 3);
  uint64_t more = stored.facts.rars.record_bytes + 4096;
  EXPECT_LT(stored.stored_bytes, disc.stored_bytes + more);

  // A picture in it stays packed, as in recompress_deflate_test.cc.
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(OtherRar("picture"), stored));
  EXPECT_EQ(stored.facts.rars.rebuilt_members, 1);
  ASSERT_OK_AND_ASSIGN(std::string picture, bedrock::ReadFileToString(
                                                "refold/testonly/picture.png"));
  EXPECT_GT(stored.stored_bytes, picture.size() * 19 / 20);

  // And in a zip inside, or of a rar inside a zip.
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(OtherRar("zip_inside"), stored));
  EXPECT_EQ(stored.facts.rars.archives, 1);
  EXPECT_EQ(stored.facts.zips.archives, 1);
  EXPECT_EQ(stored.facts.zips.rebuilt_members, 3);

  ASSERT_OK_AND_ASSIGN(std::string rar,
                       bedrock::ReadFileToString(OtherRar("disc")));
  ASSERT_OK_AND_ASSIGN(
      std::string path,
      Write("a.zip",
            Zip(std::array{ZippedFile{.name = "a.rar", .contents = rar}},
                ZipProgram::kInfoZip, {})));
  ASSERT_OK_AND_ASSIGN(StoredContainer zip,
                       RecompressContainer(*store_, path, {.scratch = root_}));
  EXPECT_EQ(zip.facts.rars.rebuilt_members, 3);
  EXPECT_LT(zip.stored_bytes, disc.stored_bytes + more + 4096);
  EXPECT_THAT(store_->Verify(zip.id), IsOk());
  ExpectAllIsNeeded();
}

TEST_F(RecompressRarTest, OneThatWasStoredWholeIsUpgraded) {
  ASSERT_OK_AND_ASSIGN(std::string rar,
                       bedrock::ReadFileToString(OtherRar("disc")));
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(rar)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // By a refold that knew no rar.
  ASSERT_THAT(store_->NoteTried(id, "contents", 1), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &one, const absl::StatusOr<Upgraded> &result) {
                if (one == id && result.ok()) saved = result->saved;
                return result.status();
              }),
      IsOk());
  EXPECT_GT(saved, 0);
  EXPECT_THAT(store_->FindRecipe(id), IsOkAndHolds(Optional(_)));
  EXPECT_THAT(store_->Verify(id), IsOk());
}

// Neither a file that is no rar nor a volume that comes twice has a place in
// the set. Each is planned alone then, and counted once.
TEST_F(RecompressRarTest, WhatIsNoSetInsideAnArchiveIsPlannedAlone) {
  std::vector<ZippedFile> files;
  for (const std::string &path : VolumesOfRealRar("rar_4_20_m3_volumes")) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
    files.push_back(
        {.name = path.substr(path.rfind('/') + 1), .contents = bytes});
  }
  uint64_t volumes = files.size();
  std::string stem = files[0].name.substr(0, files[0].name.find('.'));
  std::vector<ZippedFile> with_junk = files;
  with_junk.push_back({.name = stem + ".part77.rar", .contents = "no rar"});
  std::vector<ZippedFile> with_one_twice = files;
  with_one_twice.push_back(
      {.name = stem + ".part77.rar", .contents = files[1].contents});
  for (const auto &[members, archives] :
       {std::pair(with_junk, volumes),
        std::pair(with_one_twice, volumes + 1)}) {
    std::string zip = Zip(members, ZipProgram::kInfoZip, {"-X", "-0"});
    ASSERT_OK_AND_ASSIGN(std::string path, Write("a.zip", zip));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer stored,
        RecompressContainer(*store_, path, {.scratch = root_}));
    EXPECT_EQ(stored.facts.rars.archives, archives);
    EXPECT_THAT(store_->Verify(stored.id), IsOk());
  }
}

// Before, each volume was planned alone, which found nothing.
TEST_F(RecompressRarTest, VolumesThatWereStoredWholeAreUpgraded) {
  std::vector<ZippedFile> files;
  for (const std::string &path : VolumesOfRealRar("volumes_of_disc")) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, bedrock::ReadFileToString(path));
    files.push_back(
        {.name = path.substr(path.rfind('/') + 1), .contents = bytes});
  }
  std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X", "-0"});
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(zip)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  ASSERT_THAT(store_->NoteTried(id, "contents", 5), IsOk());
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &result) {
                return result.status();
              }),
      IsOk());
  EXPECT_THAT(store_->FindRecipe(id), IsOkAndHolds(Optional(_)));
  EXPECT_THAT(store_->Verify(id), IsOk());
}

TEST_F(RecompressRarTest, WhatIsDamagedOrTooLongStaysPacked) {
  ASSERT_OK_AND_ASSIGN(
      std::string rar,
      bedrock::ReadFileToString(VolumesOfRealRar("rar_4_20_m3").at(0)));
  // The first member is the text.
  std::string bad = rar;
  bad.replace(20'000, 100, std::string(100, 'x'));
  ASSERT_OK_AND_ASSIGN(std::string path, Write("bad.rar", bad));
  StoredRar stored;
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(path, stored));
  EXPECT_EQ(stored.facts.rars.members, 5);

  ASSERT_OK_AND_ASSIGN(path, Write("good.rar", rar));
  ASSERT_OK_AND_ASSIGN(
      stored,
      RecompressRar(*store_, path, {.scratch = root_, .most_unpacked = 10}));
  EXPECT_EQ(stored.facts.rars.rebuilt_members, 0);
  EXPECT_GE(stored.facts.rars.too_long_members, 4);
  EXPECT_THAT(store_->Verify(stored.volumes[0].id), IsOk());
  // Its last header is cut.
  ASSERT_OK_AND_ASSIGN(path, Write("cut.rar", rar.substr(0, rar.size() / 2)));
  ASSERT_NO_FATAL_FAILURE(StoreAndRead(path, stored));
  EXPECT_EQ(stored.stored_bytes, stored.size);
  EXPECT_EQ(stored.facts.rars.unreadable_archives, 1);
}

// With each bit of its bytes wrong, one at a time, and cut at each place.
TEST_F(RecompressRarTest, WhateverIsDamagedItComesBack) {
  ASSERT_OK_AND_ASSIGN(const std::string kRar,
                       bedrock::ReadFileToString(OtherRar("small")));
  ASSERT_LT(kRar.size(), 400);
  size_t rebuilt = 0;
  auto comes_back = [&](const std::string &bytes) {
    ContainerFacts facts;
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Scratch> scratch,
                         Scratch::Make(root_, 1 << 20));
    std::unique_ptr<const Bytes> whole = InMemory(bytes);
    ASSERT_OK_AND_ASSIGN(std::optional<ObjectPlan> plan,
                         PlanContainer({.name = "a.rar", .bytes = whole.get()},
                                       Mode::kNormal, *scratch, facts));
    if (!plan.has_value()) return;
    rebuilt += facts.rars.rebuilt_members;
    ASSERT_OK_AND_ASSIGN(ObjectId id, IdOf(*whole));
    EXPECT_TRUE(plan->Has(id));
    EXPECT_THAT(plan->Try(), IsOk());
  };
  ASSERT_NO_FATAL_FAILURE(comes_back(kRar));
  EXPECT_EQ(rebuilt, 1);
  for (size_t i = 0; i < kRar.size() * 8; ++i) {
    SCOPED_TRACE(i);
    std::string bad = kRar;
    bad[i / 8] = static_cast<char>(bad[i / 8] ^ 1 << i % 8);
    ASSERT_NO_FATAL_FAILURE(comes_back(bad));
  }
  // Some that are damaged unpack to something else, and are made again all the
  // same.
  EXPECT_GT(rebuilt, 100);
  for (size_t size = 0; size <= kRar.size(); ++size) {
    SCOPED_TRACE(size);
    ASSERT_NO_FATAL_FAILURE(comes_back(kRar.substr(0, size)));
  }
}

TEST_F(RecompressRarTest, WhatIsNoRarIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string path, Write("a.rar", "Rar"));
  EXPECT_THAT(IsRar(path), IsOkAndHolds(false));
  EXPECT_THAT(Recompress(path), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(IsRar(OtherRar("disc")), IsOkAndHolds(true));
}

}  // namespace
}  // namespace refold
