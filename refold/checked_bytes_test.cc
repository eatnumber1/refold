// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checked_bytes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// Four parts, the last of them short.
constexpr size_t kSize = 3 * kPartBytes + 1000;

std::string Noise() {
  std::mt19937 random(3);
  std::string noise(kSize, '\0');
  std::ranges::generate(noise, [&] { return static_cast<char>(random()); });
  return noise;
}

// Keeps the size of each read.
class Watched : public Bytes {
 public:
  Watched(std::string content, std::vector<size_t> &reads)
      : bytes_(std::move(content)), reads_(reads) {}
  uint64_t size() const override { return bytes_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    reads_.push_back(out.size());
    return bytes_.ReadAt(offset, out);
  }

 private:
  MemoryBytes bytes_;
  std::vector<size_t> &reads_;
};

// `bytes` as those of the object `original`.
absl::StatusOr<std::unique_ptr<const Bytes>> Check(
    const std::string &original, std::unique_ptr<const Bytes> bytes,
    PartCache &cache) {
  TreeHasher hasher;
  hasher.Update(bedrock::BlobOf(original));
  TreeHasher::Tree tree = hasher.Finish();
  absl::StatusOr<PartChecker> checker =
      PartChecker::Create(tree.id, bytes->size(), InMemory(tree.kept));
  if (!checker.ok()) return checker.status();
  return CheckEachRead(std::move(bytes), tree.id, *std::move(checker), cache,
                       "from a test");
}

TEST(CheckedBytesTest, ReadsWholePartsAndEachOnce) {
  std::string content = Noise();
  std::vector<size_t> reads;
  PartCache cache(2);
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<const Bytes> bytes,
      Check(content, std::make_unique<Watched>(content, reads), cache));
  // Many small ones in the first two parts.
  for (size_t offset = 0; offset + 5000 <= 2 * kPartBytes; offset += 5000) {
    ASSERT_THAT(ReadText(*bytes, offset, 5000),
                IsOkAndHolds(content.substr(offset, 5000)));
  }
  EXPECT_THAT(reads, ElementsAre(kPartBytes, kPartBytes));
  // Whole parts go where they are wanted, all at once.
  reads.clear();
  EXPECT_THAT(ReadText(*bytes, 0, kSize), IsOkAndHolds(content));
  EXPECT_THAT(reads, ElementsAre(kSize));
  // The last part takes the place of the first, which was used less lately.
  reads.clear();
  EXPECT_THAT(ReadText(*bytes, kSize - 1, 1),
              IsOkAndHolds(content.substr(kSize - 1)));
  EXPECT_THAT(ReadText(*bytes, kPartBytes + 1, 1),
              IsOkAndHolds(content.substr(kPartBytes + 1, 1)));
  EXPECT_THAT(ReadText(*bytes, 1, 1), IsOkAndHolds(content.substr(1, 1)));
  EXPECT_THAT(reads, ElementsAre(1000, kPartBytes));

  EXPECT_THAT(ReadText(*bytes, kSize - 1, 2),
              StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(CheckedBytesTest, OnlyADamagedPartCannotBeRead) {
  std::string content = Noise();
  std::string damaged = content;
  damaged[kPartBytes + 10] ^= 1;
  PartCache cache(2);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Check(content, InMemory(damaged), cache));
  EXPECT_THAT(ReadText(*bytes, 0, kPartBytes),
              IsOkAndHolds(content.substr(0, kPartBytes)));
  EXPECT_THAT(ReadText(*bytes, 2 * kPartBytes, 10),
              IsOkAndHolds(content.substr(2 * kPartBytes, 10)));
  // Also a byte that is right, and more than once.
  for (size_t offset :
       {kPartBytes - 1, kPartBytes, kPartBytes + 1, kPartBytes + 1}) {
    EXPECT_THAT(
        ReadText(*bytes, offset, kPartBytes),
        StatusIs(absl::StatusCode::kDataLoss, HasSubstr("from a test")));
  }
}

TEST(CheckedBytesTest, SeveralThreadsMayRead) {
  std::string content = Noise();
  PartCache cache(2);
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> bytes,
                       Check(content, InMemory(content), cache));
  std::vector<std::thread> threads;
  for (uint32_t seed = 0; seed < 4; ++seed) {
    threads.emplace_back([&, seed] {
      std::mt19937 random(seed);
      for (int i = 0; i < 100; ++i) {
        size_t offset = random() % kSize;
        size_t size = random() % (kSize - offset);
        absl::StatusOr<std::string> read = ReadText(*bytes, offset, size);
        EXPECT_TRUE(read.ok() && *read == content.substr(offset, size));
      }
    });
  }
  for (std::thread &thread : threads) thread.join();
}

}  // namespace
}  // namespace refold
