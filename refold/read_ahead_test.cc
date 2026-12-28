// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_ahead.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Lt;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

constexpr uint64_t kPart = 10;

// The byte at `offset` of all sources here.
uint8_t ByteAt(uint64_t offset) {
  return static_cast<uint8_t>(offset * 7 + offset / 256);
}

// Parts of kPart bytes, that know which of them were read.
class Source : public Bytes {
 public:
  // `before` is called for each part before it is made.
  explicit Source(
      uint64_t size, std::function<absl::Status(uint64_t)> before =
                         [](uint64_t) { return absl::OkStatus(); })
      : size_(size), before_(std::move(before)) {}

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    if (absl::Status status = CheckRange(size_, offset, out.size());
        !status.ok()) {
      return status;
    }
    {
      absl::MutexLock lock(mutex_);
      made_.push_back(offset / kPart);
    }
    if (absl::Status status = before_(offset / kPart); !status.ok()) {
      return status;
    }
    for (uint8_t &byte : out) byte = ByteAt(offset++);
    return absl::OkStatus();
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    std::vector<uint64_t> parts = {offset / kPart * kPart};
    while (parts.back() < size_ && parts.size() <= most) {
      parts.push_back(std::min(parts.back() + kPart, size_));
    }
    return parts;
  }

  // Which were made since the last call.
  std::vector<uint64_t> TakeMade() const {
    absl::MutexLock lock(mutex_);
    return std::exchange(made_, {});
  }
  // Waits until there are so many.
  void AwaitMade(size_t count) const {
    absl::MutexLock lock(mutex_);
    auto enough = [&]() ABSL_SHARED_LOCKS_REQUIRED(mutex_) {
      return made_.size() >= count;
    };
    mutex_.Await(absl::Condition(&enough));
  }

 private:
  const uint64_t size_;
  const std::function<absl::Status(uint64_t)> before_;
  mutable absl::Mutex mutex_;
  mutable std::vector<uint64_t> made_ ABSL_GUARDED_BY(mutex_);
};

// `bytes`, which it does not own.
class Lent : public Bytes {
 public:
  explicit Lent(const Bytes &bytes) : bytes_(bytes) {}
  uint64_t size() const override { return bytes_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return bytes_.ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return bytes_.PartsFrom(offset, most);
  }

 private:
  const Bytes &bytes_;
};

// `source`, with threads of its own.
class Ahead : public Bytes {
 public:
  Ahead(
      const Bytes &source, size_t threads, uint64_t begins_after = 0,
      std::function<void()> stop = [] {})
      : threads_(threads, begins_after),
        bytes_(ReadAhead(std::make_unique<Lent>(source), threads_,
                         std::move(stop))) {}
  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return bytes_->ReadAt(offset, out);
  }

 private:
  PartThreads threads_;
  std::unique_ptr<const Bytes> bytes_;
};

void ExpectReads(const Bytes &bytes, uint64_t offset, size_t count) {
  std::vector<uint8_t> out(count);
  ASSERT_THAT(bytes.ReadAt(offset, out), IsOk());
  for (uint8_t byte : out) ASSERT_EQ(byte, ByteAt(offset++));
}

TEST(ReadAheadTest, WithoutThreadsEachPartIsMadeWhenItIsRead) {
  const Source source(95);
  const Ahead bytes(source, 0);
  EXPECT_EQ(bytes.size(), 95);
  ExpectReads(bytes, 15, 20);
  EXPECT_THAT(source.TakeMade(), ElementsAre(1, 2, 3));
  // They are kept.
  ExpectReads(bytes, 10, 30);
  EXPECT_THAT(source.TakeMade(), IsEmpty());
  ExpectReads(bytes, 0, 95);
  EXPECT_THAT(source.TakeMade(), ElementsAre(0, 4, 5, 6, 7, 8, 9));
  std::vector<uint8_t> out(2);
  EXPECT_THAT(bytes.ReadAt(94, out), StatusIs(absl::StatusCode::kOutOfRange));
}

TEST(ReadAheadTest, TheOnesOfOneReadAreMadeAtTheSameTime) {
  // None is done before all four have begun.
  absl::Mutex mutex;
  int begun = 0;
  const Source source(100, [&](uint64_t) {
    absl::MutexLock lock(mutex);
    ++begun;
    auto all = [&] { return begun >= 4; };
    mutex.Await(absl::Condition(&all));
    return absl::OkStatus();
  });
  const Ahead bytes(source, 3, 1000);
  ExpectReads(bytes, 35, 30);
  EXPECT_THAT(source.TakeMade(), UnorderedElementsAre(3, 4, 5, 6));
}

TEST(ReadAheadTest, ReadsAheadOnlyForThoseWhoReadOn) {
  const Source source(1000);
  const Ahead bytes(source, 5);
  // Here and there.
  for (uint64_t part : std::vector<uint64_t>{0, 50, 20, 70, 10}) {
    ExpectReads(bytes, part * kPart + 2, 3);
    EXPECT_THAT(source.TakeMade(), ElementsAre(part));
  }
  // And on from there, in small steps.
  ExpectReads(bytes, 105, 5);
  EXPECT_THAT(source.TakeMade(), IsEmpty());
  ExpectReads(bytes, 110, 5);
  source.AwaitMade(3);
  EXPECT_THAT(source.TakeMade(), UnorderedElementsAre(11, 12, 13));
  ExpectReads(bytes, 115, 5);
  EXPECT_THAT(source.TakeMade(), IsEmpty());
  ExpectReads(bytes, 120, 10);
  source.AwaitMade(3);
  EXPECT_THAT(source.TakeMade(), UnorderedElementsAre(14, 15, 16));
  // No more than there are threads.
  ExpectReads(bytes, 130, 10);
  source.AwaitMade(2);
  EXPECT_THAT(source.TakeMade(), UnorderedElementsAre(17, 18));
}

TEST(ReadAheadTest, ReadsNotAheadForALookAtTheBeginning) {
  const Source source(1000);
  const Ahead bytes(source, 5, 3 * kPart);
  ExpectReads(bytes, 0, 10);
  ExpectReads(bytes, 10, 10);
  EXPECT_THAT(source.TakeMade(), ElementsAre(0, 1));
  ExpectReads(bytes, 20, 10);
  source.AwaitMade(5);
  EXPECT_THAT(source.TakeMade(), UnorderedElementsAre(2, 3, 4, 5, 6));
}

TEST(ReadAheadTest, ManyMayReadAtOnce) {
  constexpr uint64_t kSize = 50'003;
  PartThreads threads(4, 0);
  // One is read through another, so that all threads may wait for others.
  std::unique_ptr<const Bytes> inner =
      ReadAhead(std::make_unique<Source>(kSize), threads, [] {});
  auto outer = std::make_unique<Source>(kSize, [&](uint64_t part) {
    std::vector<uint8_t> out(35);
    return inner->ReadAt(part * 9, out);
  });
  std::unique_ptr<const Bytes> bytes =
      ReadAhead(std::move(outer), threads, [] {});
  std::vector<std::jthread> readers;
  for (uint32_t seed = 0; seed < 6; ++seed) {
    readers.emplace_back([&, seed] {
      std::mt19937 random(seed);
      uint64_t offset = 0;
      for (int i = 0; i < 2000; ++i) {
        if (random() % 8 == 0) offset = random() % kSize;
        size_t count = std::min<uint64_t>(random() % 60, kSize - offset);
        ASSERT_NO_FATAL_FAILURE(ExpectReads(*bytes, offset, count));
        offset += count;
      }
    });
  }
}

TEST(ReadAheadTest, AnErrorIsOfItsPartAlone) {
  bool is_bad = true;
  const Source source(100, [&](uint64_t part) {
    return part == 4 && is_bad ? absl::DataLossError("bad") : absl::OkStatus();
  });
  for (size_t threads : {size_t{0}, size_t{3}}) {
    is_bad = true;
    const Ahead bytes(source, threads);
    ExpectReads(bytes, 0, 40);
    std::vector<uint8_t> out(20);
    EXPECT_THAT(bytes.ReadAt(35, out),
                StatusIs(absl::StatusCode::kDataLoss, "bad"));
    EXPECT_THAT(bytes.ReadAt(45, std::span(out).first(1)),
                StatusIs(absl::StatusCode::kDataLoss, "bad"));
    ExpectReads(bytes, 50, 50);
    // It is made again, and may be right then.
    is_bad = false;
    ExpectReads(bytes, 35, 20);
  }
}

TEST(ReadAheadTest, TheEndStopsWhatIsReadAhead) {
  absl::Mutex mutex;
  bool is_stopped = false;
  const Source source(1000, [&](uint64_t part) {
    if (part < 3) return absl::OkStatus();
    absl::MutexLock lock(mutex);
    mutex.Await(absl::Condition(&is_stopped));
    return absl::CancelledError("stopped");
  });
  auto bytes = std::make_unique<Ahead>(source, 2, 0, [&] {
    absl::MutexLock lock(mutex);
    is_stopped = true;
  });
  ExpectReads(*bytes, 0, 30);
  source.AwaitMade(5);
  bytes = nullptr;
  // Those that had not begun never do.
  EXPECT_THAT(source.TakeMade(), SizeIs(5));
}

// Says what it likes about its parts, each time another thing, and in the end
// always the last one.
class Liar : public Bytes {
 public:
  explicit Liar(std::vector<std::vector<uint64_t>> parts, uint64_t size = 100)
      : size_(size), parts_(std::move(parts)) {}
  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t /*offset*/,
                      std::span<uint8_t> out) const override {
    sizes_.push_back(out.size());
    std::ranges::fill(out, uint8_t{'a'});
    return absl::OkStatus();
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(
      uint64_t /*offset*/, size_t /*most*/) const override {
    return parts_[std::min(asked_++, parts_.size() - 1)];
  }
  // How much was read each time.
  const std::vector<size_t> &sizes() const { return sizes_; }

 private:
  const uint64_t size_;
  const std::vector<std::vector<uint64_t>> parts_;
  mutable size_t asked_ = 0;
  mutable std::vector<size_t> sizes_;
};

TEST(ReadAheadTest, APartKeepsItsSize) {
  const Liar liar(std::vector<std::vector<uint64_t>>{{0, 5}, {0, 90}});
  const Ahead bytes(liar, 0);
  std::vector<uint8_t> out(80);
  EXPECT_THAT(bytes.ReadAt(0, std::span(out).first(1)), IsOk());
  // It has the first 5 bytes, but now they are to be the first 90.
  EXPECT_THAT(bytes.ReadAt(0, out), StatusIs(absl::StatusCode::kInternal));
}

// Else a few of them would take the room of all others, again and again.
TEST(ReadAheadTest, OfALargePartOnlyThatIsReadWhichIsAskedFor) {
  constexpr uint64_t kLarge = uint64_t{40} << 20;
  const Liar large(std::vector<std::vector<uint64_t>>{{0, kLarge, 2 * kLarge}},
                   2 * kLarge);
  const Ahead bytes(large, 3);
  std::vector<uint8_t> out(10);
  EXPECT_THAT(bytes.ReadAt(3, out), IsOk());
  EXPECT_THAT(bytes.ReadAt(kLarge - 4, out), IsOk());
  EXPECT_THAT(large.sizes(), ElementsAre(10, 4, 6));

  // Nor is one begun ahead of time.
  const Liar later(std::vector<std::vector<uint64_t>>{{0, 10, kLarge}}, kLarge);
  const Ahead beginning(later, 3);
  EXPECT_THAT(beginning.ReadAt(0, out), IsOk());
  EXPECT_THAT(beginning.ReadAt(5, out), IsOk());
  EXPECT_THAT(later.sizes(), ElementsAre(10, 5));
}

TEST(ReadAheadTest, BelievesNoPartsThatMakeNoSense) {
  std::vector<uint8_t> out(10);
  // The bytes from 50 on are read.
  for (const std::vector<uint64_t> &parts : {std::vector<uint64_t>{50},
                                             {51, 60},
                                             {40, 50},
                                             {40, 60, 60},
                                             {40, 60, 55},
                                             {40, 101},
                                             {0, 40, 60},
                                             {0, ~uint64_t{0}}}) {
    EXPECT_THAT(Ahead(Liar(std::vector<std::vector<uint64_t>>{parts}), 2)
                    .ReadAt(50, out),
                StatusIs(absl::StatusCode::kInternal));
  }
  // It has none, or few.
  for (const std::vector<uint64_t> &parts :
       {std::vector<uint64_t>{}, {50, 60}, {0, 100}, {40, 60, 61}}) {
    EXPECT_THAT(Ahead(Liar(std::vector<std::vector<uint64_t>>{parts}), 2)
                    .ReadAt(50, out),
                IsOk());
    EXPECT_THAT(out, Each('a'));
  }
}

}  // namespace
}  // namespace refold
