// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/general_pack.h"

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

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Lt;

constexpr size_t kHeader = 34;

absl::StatusOr<std::string> Written(
    absl::FunctionRef<absl::StatusOr<uint64_t>(const bedrock::FileDescriptor &)>
        write) {
  ASSIGN_OR_RETURN(bedrock::FileDescriptor out,
                   OpenBytes("", testing::TempDir()));
  ASSIGN_OR_RETURN(uint64_t size, write(out));
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> file, BorrowFile(out));
  EXPECT_EQ(file->size(), size);
  return ReadAll(*file);
}

absl::StatusOr<std::string> Pack(std::string_view content,
                                 const GeneralPackOptions &options) {
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  return Written([&](const bedrock::FileDescriptor &out) {
    return WriteGeneralPack(*computing, *InMemory(content), options, out);
  });
}

absl::StatusOr<std::unique_ptr<const Bytes>> Open(std::string_view packed) {
  return OpenOwning(GeneralDeepPackFunction(), "", Own(InMemory(packed)));
}

std::string Text(size_t size) {
  std::mt19937 random(1);
  constexpr std::array<std::string_view, 8> kWords = {
      "the", "store", "keeps", "each", "object", "once", "and", "nothing"};
  std::string text;
  while (text.size() < size) {
    text += kWords[random() % kWords.size()];
    text += random() % 9 == 0 ? ".\n" : " ";
  }
  text.resize(size);
  return text;
}

// Of 12 bytes: a number that counts, one that changes little, and noise.
std::string Records(size_t size) {
  std::mt19937 random(2);
  std::string records;
  uint32_t slow = 5'000;
  for (uint32_t i = 0; records.size() < size; ++i) {
    slow += random() % 7;
    for (uint32_t number : {i, slow, static_cast<uint32_t>(random() & 0xFF)}) {
      for (int shift = 0; shift < 32; shift += 8) {
        records += static_cast<char>(number >> shift & 0xFF);
      }
    }
  }
  records.resize(size);
  return records;
}

// Calls of a few functions from many places, between other instructions.
std::string Calls(size_t size, bool is_power_pc) {
  std::mt19937 random(3);
  std::string code;
  while (code.size() < size) {
    uint32_t to = static_cast<uint32_t>(random() % 20) * 0x1230;
    uint32_t distance = to - static_cast<uint32_t>(code.size());
    if (is_power_pc) {
      uint32_t word = 0x4800'0001 | (distance & 0x03FF'FFFC);
      for (int shift = 24; shift >= 0; shift -= 8) {
        code += static_cast<char>(word >> shift & 0xFF);
      }
      code += {0x38, 0x60, 0, static_cast<char>(random() % 4)};
    } else {
      distance -= 5;
      code += static_cast<char>(0xE8);
      for (int shift = 0; shift < 32; shift += 8) {
        code += static_cast<char>(distance >> shift & 0xFF);
      }
      code += {0x6A, static_cast<char>(random() % 4)};
    }
  }
  code.resize(size);
  return code;
}

std::string Noise(size_t size) {
  std::mt19937 random(4);
  std::string noise(size, '\0');
  for (char &byte : noise) byte = static_cast<char>(random() & 0xFF);
  return noise;
}

GeneralPackOptions Small() {
  GeneralPackOptions options;
  options.most_table_bits = 14;
  options.sample = 4'096;
  return options;
}

TEST(GeneralPackTest, WhatWasPackedComesBack) {
  for (const std::string &content :
       {std::string(), std::string("a"), std::string(3'000, '\0'), Text(20'000),
        Records(20'000), Calls(10'001, false), Calls(10'002, true),
        Noise(5'000)}) {
    SCOPED_TRACE(content.substr(0, 20));
    for (BranchCode code :
         {BranchCode::kNone, BranchCode::kX86, BranchCode::kPowerPc}) {
      GeneralPackOptions options = Small();
      options.settings = UsualGeneralSettings(code, content.size(), 12);
      ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content, options));
      ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Open(packed));
      EXPECT_THAT(ReadAll(*bytes), IsOkAndHolds(content));
    }
  }
}

// What looks like the beginning of a call may lie inside another one, and
// changing one may make the other look like one, or no longer.
TEST(GeneralPackTest, CallsInCallsComeBack) {
  std::mt19937 random(7);
  constexpr std::array<uint8_t, 7> kBytes = {0xE8, 0xE9, 0,   0xFF,
                                             0xFE, 1,    0x48};
  std::string content("\xE8\xE9\xFF\xFF\xFE\0\0\0", 8);
  while (content.size() < 30'000) {
    content += static_cast<char>(kBytes[random() % kBytes.size()]);
  }
  for (BranchCode code : {BranchCode::kX86, BranchCode::kPowerPc}) {
    GeneralPackOptions options = Small();
    options.settings = UsualGeneralSettings(code, content.size(), 10);
    options.settings->contexts = 0b111;
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content, options));
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Open(packed));
    ASSERT_OK_AND_ASSIGN(std::string back, ReadAll(*bytes));
    EXPECT_TRUE(back == content);
  }
}

// Counts how often more than a header is read of it.
class CountedBytes : public Bytes {
 public:
  CountedBytes(std::unique_ptr<const Bytes> bytes, int &reads)
      : bytes_(std::move(bytes)), reads_(reads) {}
  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    if (out.size() != kHeader) ++reads_;
    return bytes_->ReadAt(offset, out);
  }

 private:
  std::unique_ptr<const Bytes> bytes_;
  int &reads_;
};

// As the kinds of sectors of a disc are.
TEST(GeneralPackTest, ObjectsThatAreReadInTurnAreUnpackedOnce) {
  const std::string text = Text(2'000);
  std::unique_ptr<const Function> function = GeneralDeepPackFunction();
  int reads = 0;
  std::vector<std::unique_ptr<const Bytes>> objects;
  for (size_t i = 0; i < 3; ++i) {
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(text.substr(i), Small()));
    ASSERT_OK_AND_ASSIGN(objects.emplace_back(),
                         OpenOwning(*function, "",
                                    Own(std::make_unique<CountedBytes>(
                                        InMemory(packed), reads))));
  }
  for (uint64_t at = 0; at < 1'000; at += 100) {
    for (size_t i = 0; i < objects.size(); ++i) {
      EXPECT_THAT(ReadText(*objects[i], at, 50),
                  IsOkAndHolds(text.substr(i + at, 50)));
    }
  }
  EXPECT_EQ(reads, 3);
}

TEST(GeneralPackTest, SettingsThatCannotBeReadAreRefused) {
  const GeneralSettings kGood =
      UsualGeneralSettings(BranchCode::kNone, 100, 10);
  std::vector<GeneralSettings> bad(4, kGood);
  bad[0].contexts.reset();
  bad[1].contexts.set(GeneralContexts().size());
  bad[2].table_bits = GeneralModel::kFewestTableBits - 1;
  bad[3].table_bits = GeneralModel::kMostTableBits + 1;
  for (const GeneralSettings &settings : bad) {
    GeneralPackOptions options = Small();
    options.settings = settings;
    EXPECT_THAT(Pack("abc", options),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(GeneralPackTest, ItIsSmallerThanXz) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<Computing> computing,
                       Computing::Create());
  for (const std::string &content :
       {Text(60'000), Records(60'000), Calls(60'000, false)}) {
    SCOPED_TRACE(content.substr(0, 20));
    ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content, Small()));
    std::vector<uint64_t> groups = {content.size()};
    ASSERT_OK_AND_ASSIGN(
        std::string xz, Written([&](const bedrock::FileDescriptor &out) {
          return WriteXzBlocks(*computing, *InMemory(content), groups, out);
        }));
    EXPECT_THAT(packed.size(), Lt(xz.size() * 9 / 10));
  }
}

TEST(GeneralPackTest, NoiseHardlyGrows) {
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(Noise(50'000), Small()));
  EXPECT_THAT(packed.size(), Lt(50'000 + 1'000));
}

// What the calls are of each kind of machine code is seen by trying.
TEST(GeneralPackTest, MachineCodeIsKnown) {
  for (bool is_power_pc : {false, true}) {
    ASSERT_OK_AND_ASSIGN(std::string packed,
                         Pack(Calls(30'000, is_power_pc), Small()));
    EXPECT_EQ(packed[16], static_cast<char>(is_power_pc ? BranchCode::kPowerPc
                                                        : BranchCode::kX86));
  }
}

TEST(GeneralPackTest, AnyPartOfAnyChunkCanBeRead) {
  std::string content = Text(10'000);
  GeneralPackOptions options = Small();
  options.chunk = 3'000;
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content, options));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes, Open(packed));
  ASSERT_EQ(bytes->size(), content.size());
  EXPECT_THAT(ReadText(*bytes, 9'500, 500),
              IsOkAndHolds(content.substr(9'500, 500)));
  EXPECT_THAT(ReadText(*bytes, 2'900, 3'200),
              IsOkAndHolds(content.substr(2'900, 3'200)));
  EXPECT_THAT(ReadText(*bytes, 0, 1), IsOkAndHolds(content.substr(0, 1)));
  EXPECT_THAT(ReadText(*bytes, 9'999, 2),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(GeneralPackTest, ItIsOnlyForTheDeepArchive) {
  EXPECT_TRUE(GeneralDeepPackFunction()->is_deep());
}

TEST(GeneralPackTest, ADamagedFileNeverHarms) {
  std::string content = Text(600);
  GeneralPackOptions options = Small();
  options.most_table_bits = GeneralModel::kFewestTableBits;
  options.chunk = 400;
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack(content, options));
  std::mt19937 random(5);
  for (size_t i = 0; i < packed.size(); ++i) {
    // The table and the size may be any that is allowed, which takes memory
    // and time but is no fault.
    if (i < 8 || i == 17) continue;
    std::string damaged = packed;
    damaged[i] = static_cast<char>(static_cast<uint8_t>(damaged[i]) ^
                                   (1 + random() % 255));
    absl::StatusOr<std::unique_ptr<const Bytes>> bytes = Open(damaged);
    if (!bytes.ok()) {
      EXPECT_THAT(bytes, StatusIs(absl::StatusCode::kDataLoss));
      continue;
    }
    // A chunk may seem to have more bytes, or another code. It has as many.
    if ((*bytes)->size() > 10'000) continue;
    EXPECT_THAT(ReadAll(**bytes), IsOk()) << i;
  }
  for (size_t size = 1; size < packed.size(); ++size) {
    absl::StatusOr<std::unique_ptr<const Bytes>> bytes =
        Open(packed.substr(0, size));
    // It may end with the first chunk.
    if (bytes.ok()) {
      EXPECT_EQ((*bytes)->size(), 400U);
    } else {
      EXPECT_THAT(bytes, StatusIs(absl::StatusCode::kDataLoss));
    }
  }
}

TEST(GeneralPackTest, WhatIsNotAllowedIsRefused) {
  GeneralPackOptions options = Small();
  ASSERT_OK_AND_ASSIGN(std::string packed, Pack("abc", options));
  struct Damage {
    size_t at;
    int byte;
  };
  for (const Damage &damage :
       {Damage{.at = 0, .byte = 0}, Damage{.at = 4, .byte = 1},
        Damage{.at = 8, .byte = 200}, Damage{.at = 16, .byte = kBranchCodes},
        Damage{.at = 17, .byte = GeneralModel::kFewestTableBits - 1},
        Damage{.at = 17, .byte = GeneralModel::kMostTableBits + 1},
        Damage{.at = kHeader - 1, .byte = 0x80}}) {
    std::string damaged = packed;
    damaged[damage.at] = static_cast<char>(damage.byte);
    EXPECT_THAT(Open(damaged), StatusIs(absl::StatusCode::kDataLoss))
        << damage.at;
  }
  // Without any context.
  std::fill_n(packed.begin() + 18, kHeader - 18, '\0');
  EXPECT_THAT(Open(packed), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(GeneralDeepPackFunction(), "x", Own(InMemory(""))),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(OpenOwning(GeneralDeepPackFunction(), "", {}),
              StatusIs(absl::StatusCode::kDataLoss));
}

// Any bytes can be read as if they had been packed, by any contexts.
TEST(GeneralPackTest, AnyBytesMakeSomething) {
  std::mt19937 random(6);
  for (int round = 0; round < 30; ++round) {
    std::string noise = Noise(random() % 500);
    std::vector<uint8_t> packed(noise.begin(), noise.end());
    GeneralSettings settings;
    settings.code = static_cast<BranchCode>(random() % kBranchCodes);
    for (size_t i = 0; i < GeneralContexts().size(); ++i) {
      settings.contexts[i] = random() % 3 == 0;
    }
    settings.contexts[random() % GeneralContexts().size()] = true;
    settings.table_bits = 10 + static_cast<uint32_t>(random() % 3);
    EXPECT_EQ(UnpackGeneral(packed, 2'000, settings).size(), 2'000U);
  }
}

}  // namespace
}  // namespace refold
