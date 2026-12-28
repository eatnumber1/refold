// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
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
#include "refold/core/mode.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/functions.h"
#include "refold/recompress.h"
#include "refold/store.h"
#include "refold/testonly/fake_sound.h"
#include "refold/testonly/real_rar.h"
#include "refold/testonly/real_zip.h"
#include "refold/upgrade.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::Le;
using ::testing::Lt;

constexpr size_t kFrames = 40'000;
// Less than 7 bits for each sample. The noise has 41 values, which is 5.4 bits,
// and the notes change often.
constexpr uint64_t kMostStored = kFrames * 2 * 7 / 8;

std::string Samples(size_t channels = 2) {
  return SoundBytes(
      MakeSound({.channels = channels, .frames = kFrames * 2 / channels}));
}

class RecompressWaveTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_, bedrock::MakeTempDirectory(testing::TempDir(), "wave"));
    ASSERT_OK_AND_ASSIGN(store_,
                         Store::Open(root_ + "/store", AllFunctions(root_)));
  }

  absl::StatusOr<std::string> Write(std::string_view name,
                                    std::string_view bytes) {
    std::string path = root_ + "/" + std::string(name);
    RETURN_IF_ERROR(bedrock::WriteStringToFile(path, bytes));
    return path;
  }
  absl::StatusOr<StoredContainer> Recompress(std::string_view bytes) {
    ASSIGN_OR_RETURN(std::string path, Write("file", bytes));
    return RecompressContainer(*store_, path, {.scratch = root_});
  }
  void ExpectHas(const ObjectId &id, std::string_view bytes) {
    ASSERT_OK_AND_ASSIGN(std::shared_ptr<const Bytes> read, store_->Get(id));
    ASSERT_OK_AND_ASSIGN(std::string text, ReadAll(*read));
    EXPECT_TRUE(text == bytes);
  }

  std::string root_;
  std::unique_ptr<Store> store_;
};

TEST_F(RecompressWaveTest, AWaveIsStoredAsWhatItsSoundIsMadeFrom) {
  for (size_t channels : {1U, 2U}) {
    std::string wave = WaveOf(channels, 16, Samples(channels));
    ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(wave));
    EXPECT_THAT(stored.facts.waves.files, Eq(1U));
    EXPECT_THAT(stored.facts.waves.sample_bytes, Eq(kFrames * 4));
    EXPECT_THAT(stored.stored_bytes, Lt(kMostStored));
    ExpectHas(stored.id, wave);
  }
}

TEST_F(RecompressWaveTest, TheDeepArchiveTakesTheSmallerForm) {
  const std::string wave =
      WaveOf(2, 16, SoundBytes(MakeSound({.frames = 15'000})));
  const std::string rar =
      Rar(std::array{RarredFile{.name = "a.wav", .contents = wave}},
          /*format=*/4, {"-m0"});
  for (const std::string &file : {wave, rar}) {
    ASSERT_OK_AND_ASSIGN(std::string path, Write("file", file));
    auto stored_bytes = [&](Mode mode) -> absl::StatusOr<uint64_t> {
      ASSIGN_OR_RETURN(StoredContainer stored,
                       RecompressContainer(
                           *store_, path,
                           {.scratch = root_, .dry_run = true, .mode = mode}));
      return stored.stored_bytes;
    };
    ASSERT_OK_AND_ASSIGN(uint64_t normal, stored_bytes(Mode::kNormal));
    ASSERT_OK_AND_ASSIGN(uint64_t deep, stored_bytes(Mode::kDeep));
    EXPECT_THAT(deep, Lt(normal - 100));
  }
}

TEST_F(RecompressWaveTest, AnUpgradeGivesSoundItsDeepForm) {
  // Of this the deep archive saves more than an upgrade asks for.
  const std::string wave = WaveOf(
      2, 16,
      SoundBytes(
          MakeSound({.frames = 15'000, .loudness = 30'000, .noise = 2})));
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(wave));
  ASSERT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(false));
  ASSERT_THAT(store_->SetMode(stored.id, Mode::kDeep), IsOk());
  ASSERT_THAT(
      Upgrade(
          *store_, AllCandidates(), {.scratch = root_, .apply = true},
          [](const ObjectId & /*id*/, const absl::StatusOr<Upgraded> &result) {
            return result.status();
          }),
      IsOk());
  EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
  ExpectHas(stored.id, wave);
}

// Lines with numbers that count, which every kind of packing makes smaller.
std::string Lines() {
  std::string lines;
  for (int i = 0; i < 1'000; ++i) {
    absl::StrAppend(&lines, "Line ", i, " has ", i * i % 1000, " of them.\n");
  }
  return lines;
}

TEST_F(RecompressWaveTest, AnyFileIsStoredInTheDeepArchive) {
  const std::string zip =
      Zip(std::array{ZippedFile{.name = "a", .contents = Lines()}},
          ZipProgram::kInfoZip, {"-X"});
  for (const std::string &file : {Lines(), zip}) {
    ASSERT_OK_AND_ASSIGN(std::string path, Write("file", file));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer tried,
        RecompressContainer(
            *store_, path,
            {.scratch = root_, .dry_run = true, .mode = Mode::kDeep}));
    // A second time without a mode, which leaves it as it is.
    for (std::optional<Mode> mode : {std::optional(Mode::kDeep), {}}) {
      ASSERT_OK_AND_ASSIGN(
          StoredContainer stored,
          RecompressContainer(*store_, path, {.scratch = root_, .mode = mode}));
      EXPECT_THAT(stored.stored_bytes, Eq(tried.stored_bytes));
      EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(true));
      ExpectHas(stored.id, file);
    }
  }
}

TEST_F(RecompressWaveTest, WhatIsThereAsNormalIsPackedInANormalWay) {
  const std::string zip =
      Zip(std::array{ZippedFile{.name = "a", .contents = "b" + Lines()}},
          ZipProgram::kInfoZip, {"-X"});
  for (const std::string &file : {Lines(), zip}) {
    ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(file)));
    ASSERT_THAT(store_->AddRoot(id), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string path, Write("file", file));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer deep,
        RecompressContainer(
            *store_, path,
            {.scratch = root_, .dry_run = true, .mode = Mode::kDeep}));
    ASSERT_OK_AND_ASSIGN(
        StoredContainer stored,
        RecompressContainer(*store_, path,
                            {.scratch = root_, .mode = Mode::kDeep}));
    EXPECT_THAT(stored.stored_bytes, Gt(deep.stored_bytes));
    EXPECT_THAT(stored.stored_bytes, Lt(file.size()));
    EXPECT_THAT(store_->IsDeep(stored.id), IsOkAndHolds(false));
    ExpectHas(stored.id, file);
  }
}

TEST_F(RecompressWaveTest, AnUpgradePacksAnyFileForTheDeepArchive) {
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(Lines())));
  ASSERT_THAT(store_->AddRoot(id, /*is_manifest=*/false, Mode::kDeep), IsOk());
  ASSERT_THAT(
      Upgrade(
          *store_, AllCandidates(), {.scratch = root_, .apply = true},
          [](const ObjectId & /*id*/, const absl::StatusOr<Upgraded> &result) {
            return result.status();
          }),
      IsOk());
  // Its own bytes stay until gc.
  EXPECT_THAT(store_->IsMadeDeep(id), IsOkAndHolds(true));
  ExpectHas(id, Lines());
}

// Of a file that was cut, or whose length is wrong.
TEST_F(RecompressWaveTest, HalfAFrameAtTheEndIsKept) {
  std::string wave = WaveOf(2, 16, Samples() + "abc");
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(wave));
  EXPECT_THAT(stored.stored_bytes, Lt(kMostStored));
  ExpectHas(stored.id, wave);
}

// The deep archive takes files of any kind.
TEST_F(RecompressWaveTest, OnlyTheDeepArchivePacksWhatItDoesNotKnow) {
  for (const std::string &file : {WaveOf(2, 24, std::string(6'000, 'a')),
                                  std::string("a"), std::string()}) {
    ASSERT_OK_AND_ASSIGN(std::string path, Write("file", file));
    RecompressOptions options = {.scratch = root_, .dry_run = true};
    EXPECT_THAT(RecompressContainer(*store_, path, options),
                StatusIs(absl::StatusCode::kInvalidArgument));
    options.mode = Mode::kDeep;
    ASSERT_OK_AND_ASSIGN(StoredContainer stored,
                         RecompressContainer(*store_, path, options));
    EXPECT_TRUE(stored.is_of_no_kind);
    EXPECT_THAT(stored.stored_bytes, Le(file.size()));
    if (file.size() > 1) EXPECT_THAT(stored.stored_bytes, Lt(300U));
  }
}

// What a game has beside its sound.
std::string OtherBytes(size_t size, uint32_t seed) {
  std::mt19937 random(seed);
  std::string bytes;
  for (size_t i = 0; i < size; ++i) {
    bytes.push_back(static_cast<char>(0x80 | random()));
  }
  return bytes;
}

// Of 32,000 bytes. xz makes 28,340 of them.
constexpr uint64_t kMostPackedSound = 20'500;
std::string PackedSound(uint32_t seed) {
  return AdpcmOf(MakeSound({.channels = 1, .frames = 56'000, .seed = seed}));
}

TEST_F(RecompressWaveTest, SoundThatAGameHasPackedIsFoundInAnyFile) {
  const std::string sounds = PackedSound(1) + PackedSound(2) + PackedSound(3);
  // Three sounds behind each other are long enough to be made from the record
  // that has them already.
  const std::string file =
      OtherBytes(1'001, 1) + sounds + OtherBytes(3'000, 2) + sounds;
  const uint64_t most = 4'200 + 3 * kMostPackedSound;
  ASSERT_OK_AND_ASSIGN(StoredContainer loose, Recompress(file));
  EXPECT_THAT(loose.stored_bytes, Lt(most));
  ExpectHas(loose.id, file);

  // The second file has the sounds of the first.
  const std::string other = OtherBytes(77, 3) + PackedSound(4) + sounds;
  const std::string rar =
      Rar(std::array{RarredFile{.name = "a.bin", .contents = file},
                     RarredFile{.name = "b.bin", .contents = other}},
          /*format=*/4, {"-m0"});
  ASSERT_OK_AND_ASSIGN(StoredContainer both, Recompress(rar));
  EXPECT_THAT(both.stored_bytes, Lt(most + 1'000 + kMostPackedSound));
  ExpectHas(both.id, rar);
}

// Whoever reads one would make a whole chunk of the record for it.
TEST_F(RecompressWaveTest, AShortRepeatOfPackedSoundIsRecordedAgain) {
  std::string file;
  for (uint32_t seed = 1; seed <= 8; ++seed) file += PackedSound(seed);
  file += PackedSound(5) + PackedSound(2);
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(file));
  EXPECT_THAT(stored.stored_bytes,
              AllOf(Gt(9 * kMostPackedSound), Lt(10 * kMostPackedSound)));
  ExpectHas(stored.id, file);
}

// A record does not see that another file has nearly the same.
TEST_F(RecompressWaveTest, LargeFilesOfNearlyTheSamePackedSoundAreOneObject) {
  std::string sound = AdpcmOf(MakeSound(
      {.channels = 1, .frames = (size_t{1} << 18) * 28 + 28 * 5'000}));
  ASSERT_OK_AND_ASSIGN(StoredContainer one, Recompress(sound));
  EXPECT_THAT(one.stored_bytes, Lt(sound.size() * 65 / 100));
  ExpectHas(one.id, sound);

  std::string other = sound;
  for (size_t at : {2'000'003U, 4'000'003U}) other[at] ^= 0x11;
  const std::string rar =
      Rar(std::array{RarredFile{.name = "a.bin", .contents = sound},
                     RarredFile{.name = "b.bin", .contents = other}},
          /*format=*/4, {"-m0"});
  ASSERT_OK_AND_ASSIGN(StoredContainer both, Recompress(rar));
  EXPECT_THAT(both.stored_bytes, Lt(sound.size() * 95 / 100));
  ExpectHas(both.id, rar);
}

TEST_F(RecompressWaveTest, PackedSoundThatPacksBetterAsOtherBytesIsPacked) {
  // It repeats itself, and nothing says where it ends.
  std::string sound = PackedSound(1).substr(0, 16'000);
  std::string file = OtherBytes(100, 1);
  for (size_t i = 0; i < 10; ++i) file += sound;
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(file));
  EXPECT_THAT(stored.stored_bytes, Lt(17'000U));
  ExpectHas(stored.id, file);
}

TEST_F(RecompressWaveTest, OtherSamplesAreNotTakenForSound) {
  for (const std::string &wave :
       {WaveOf(2, 24, std::string(6'000, 'a')),
        WaveOf(6, 16, std::string(6'000, 'a')), WaveOf(2, 16, "")}) {
    EXPECT_THAT(Recompress(wave), StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

// Two of them, so that what makes the archive again is little of it.
TEST_F(RecompressWaveTest, WavesInARarOrAZipAreStoredAsLooseOnesAre) {
  const std::string one = WaveOf(2, 16, Samples());
  const std::string other =
      WaveOf(2, 16, SoundBytes(MakeSound({.frames = kFrames, .seed = 2})));
  constexpr uint64_t kMost = kMostStored * 2 * 11 / 10;

  std::string rar =
      Rar(std::array{RarredFile{.name = "a.wav", .contents = one},
                     RarredFile{.name = "b.wav", .contents = other}},
          /*format=*/4, {"-m5"});
  ASSERT_OK_AND_ASSIGN(std::string path, Write("a.rar", rar));
  ASSERT_OK_AND_ASSIGN(StoredRar stored,
                       RecompressRar(*store_, path, {.scratch = root_}));
  EXPECT_THAT(stored.facts.waves.files, Eq(2U));
  EXPECT_THAT(stored.stored_bytes, Lt(kMost));
  ASSERT_EQ(stored.volumes.size(), 1U);
  ExpectHas(stored.volumes[0].id, rar);

  std::string zip =
      Zip(std::array{ZippedFile{.name = "a.wav", .contents = one},
                     ZippedFile{.name = "b.wav", .contents = other}},
          ZipProgram::kInfoZip, {"-X"});
  ASSERT_OK_AND_ASSIGN(StoredContainer zipped, Recompress(zip));
  EXPECT_THAT(zipped.facts.waves.files, Eq(2U));
  EXPECT_THAT(zipped.stored_bytes, Lt(kMost));
  ExpectHas(zipped.id, zip);
}

// Such as takes of one sound, of which each record would have it again.
TEST_F(RecompressWaveTest, WavesThatAreNearlyTheSameArePackedTogether) {
  std::string samples = SoundBytes(MakeSound({.frames = 5'000}));
  std::vector<ZippedFile> files;
  for (size_t i = 0; i < 10; ++i) {
    samples[1'000 * i] = static_cast<char>(samples[1'000 * i] ^ 1);
    files.push_back({.name = "take" + std::to_string(i) + ".wav",
                     .contents = WaveOf(2, 16, samples)});
  }
  std::string zip = Zip(files, ZipProgram::kInfoZip, {"-X"});
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(zip));
  EXPECT_THAT(stored.stored_bytes, Lt(samples.size() * 3 / 2));
  ExpectHas(stored.id, zip);
}

// A short piece that a game plays over and over, a hundred times.
TEST_F(RecompressWaveTest, SoundThatIsSmallerWhenPackedIsPacked) {
  std::string piece = SoundBytes(MakeSound({.frames = 1'000, .noise = 5'000}));
  std::string samples;
  for (int i = 0; i < 100; ++i) samples += piece;
  std::string wave = WaveOf(2, 16, samples);
  ASSERT_OK_AND_ASSIGN(StoredContainer stored, Recompress(wave));
  EXPECT_THAT(stored.stored_bytes, Lt(piece.size() * 5 / 4));
  ExpectHas(stored.id, wave);
}

TEST_F(RecompressWaveTest, ADiscOfNothingButSoundIsNoChd) {
  // Whole sectors. FLAC does not see that it was made five times louder.
  constexpr size_t kDiscFrames = 588 * 100;
  std::vector<int16_t> sound =
      MakeSound({.frames = kDiscFrames, .loudness = 5'000});
  for (int16_t &sample : sound) sample = static_cast<int16_t>(sample * 5);
  std::string samples = SoundBytes(sound);
  ASSERT_THAT(Write("a.bin", samples).status(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string path, Write("a.cue",
                                               "FILE \"a.bin\" BINARY\n"
                                               "  TRACK 01 AUDIO\n"
                                               "    INDEX 01 00:00:00\n"));
  ASSERT_OK_AND_ASSIGN(StoredDisc stored,
                       RecompressDisc(*store_, path, {.scratch = root_}));
  EXPECT_THAT(stored.stored_bytes, Lt(kDiscFrames * 2 * 7 / 8));
  for (const auto &file : stored.files) {
    if (file.name == "a.bin") ExpectHas(file.id, samples);
  }
}

TEST_F(RecompressWaveTest, AnUpgradeFindsTheSoundOfWhatIsStoredWhole) {
  std::string wave = WaveOf(2, 16, Samples());
  ASSERT_OK_AND_ASSIGN(ObjectId id, store_->Put(*InMemory(wave)));
  ASSERT_THAT(store_->AddRoot(id), IsOk());
  // The last refold that did not know of it looked here.
  ASSERT_THAT(store_->NoteTried(id, "contents", 9), IsOk());
  uint64_t saved = 0;
  ASSERT_THAT(
      Upgrade(*store_, AllCandidates(), {.scratch = root_, .apply = true},
              [&](const ObjectId &, const absl::StatusOr<Upgraded> &one) {
                if (one.ok()) saved += one->saved;
                return one.status();
              }),
      IsOk());
  EXPECT_THAT(saved, Gt(wave.size() - kMostStored));
  ExpectHas(id, wave);
}

}  // namespace
}  // namespace refold
