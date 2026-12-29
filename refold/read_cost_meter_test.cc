// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether read_cost_test would find a form whose reads cost more in a larger
// object: forms that do, each in one way, and some that do not.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/isolated.h"
#include "refold/testonly/cost.h"
#include "refold/testonly/read_cost.h"
#include "refold/testonly/work_meter.h"

namespace refold {
namespace {

constexpr size_t kChunk = 4096;
// The smaller object has as few as some in read_cost_test.
constexpr size_t kChunks = 5;

enum class Flaw : uint8_t {
  kNone,
  // Looks for the chunk in half of the chunks, and then in half of those.
  kSearches,
  // Begins at the first byte, as what has no checkpoints does.
  kDecodesAllBefore,
  // Looks at all chunks from the first one on.
  kLooksAtEach,
  kReadsAll,
  // Has room for the whole object.
  kKeepsAll,
  // Copies the whole object, which is hardly a step.
  kCopiesAll,
  kOpensAll,
  // Has two copies of the object, and compares them.
  kComparesAll,
};

uint8_t Mix(uint8_t byte) { return static_cast<uint8_t>(byte * 7 + 1); }

// Its input, each byte of it changed.
class FlawedBytes : public Bytes {
 public:
  FlawedBytes(const Bytes &input, Flaw flaw) : input_(input), flaw_(flaw) {
    if (flaw_ != Flaw::kComparesAll) return;
    first_.resize(input_.size());
    second_.resize(input_.size());
  }

  uint64_t size() const override { return input_.size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    if (first_ != second_) return absl::DataLossError("not the same");
    uint64_t first = Find(offset);
    std::vector<uint8_t> all;
    if (flaw_ == Flaw::kReadsAll || flaw_ == Flaw::kCopiesAll) {
      all.resize(size());
      if (flaw_ == Flaw::kReadsAll) RETURN_IF_ERROR(input_.ReadAt(0, all));
    } else if (flaw_ == Flaw::kKeepsAll) {
      all.reserve(size());
    }
    std::vector<uint8_t> chunk(kChunk);
    for (uint64_t begin = first; begin < offset + out.size(); begin += kChunk) {
      size_t count = std::min<uint64_t>(kChunk, size() - begin);
      RETURN_IF_ERROR(input_.ReadAt(begin, std::span(chunk).first(count)));
      for (size_t i = 0; i < count; ++i) {
        uint8_t byte = Mix(chunk[i]);
        if (begin + i >= offset && begin + i - offset < out.size()) {
          out[begin + i - offset] = byte;
        }
      }
    }
    return absl::OkStatus();
  }

 private:
  // Where to begin.
  uint64_t Find(uint64_t offset) const {
    if (flaw_ == Flaw::kDecodesAllBefore) return 0;
    uint64_t begin = 0;
    if (flaw_ == Flaw::kLooksAtEach) {
      while (begin + kChunk <= offset) begin += Opaque(kChunk);
      return begin;
    }
    if (flaw_ == Flaw::kSearches) {
      uint64_t end = size() / kChunk + 1;
      while (end - begin > 1) {
        uint64_t middle = begin + (end - begin) / 2;
        (middle * kChunk <= offset ? begin : end) = middle;
      }
      return begin * kChunk;
    }
    return offset / kChunk * kChunk;
  }
  // So that the compiler does not make a division of the loop.
  static uint64_t Opaque(uint64_t number) {
    volatile uint64_t opaque = number;
    return opaque;
  }

  const Bytes &input_;
  Flaw flaw_;
  std::vector<uint8_t> first_;
  std::vector<uint8_t> second_;
};

class FlawedFunction : public Function {
 public:
  explicit FlawedFunction(Flaw flaw) : flaw_(flaw) {}

  std::string_view name() const override { return "flawed"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view /*parameters*/, Inputs inputs) const override {
    if (flaw_ == Flaw::kOpensAll) RETURN_IF_ERROR(ReadAll(*inputs[0]).status());
    return std::make_unique<FlawedBytes>(*inputs[0], flaw_);
  }

 private:
  Flaw flaw_;
};

struct Growing {
  std::string open;
  std::string read;
};

// Without the numbers.
std::string NamesOf(std::string_view growing) {
  std::vector<std::string_view> names = absl::StrSplit(growing, ", ");
  for (std::string_view &name : names) {
    name = name.substr(0, name.find_first_of("0123456789"));
    name = absl::StripSuffix(name, " ");
  }
  return absl::StrJoin(names, ", ");
}

absl::StatusOr<Growing> GrowingPartsOf(const Function &function) {
  std::vector<Cost> open;
  std::vector<Cost> read;
  for (size_t times : {size_t{1}, size_t{8}}) {
    std::string content(times * kChunks * kChunk, 'a');
    std::unique_ptr<const Bytes> input = InMemory(content);
    ASSIGN_OR_RETURN(
        ReadCost cost,
        MeasureReads(function, "", std::array{input.get()}, times));
    EXPECT_EQ(cost.object_bytes, content.size());
    // A chunk is decoded byte by byte, or many at once.
    EXPECT_GT(cost.read.steps, kChunk / 64);
    EXPECT_GE(cost.read.input_bytes, kChunk);
    EXPECT_GE(cost.read.most_memory, kChunk);
    open.push_back(cost.open);
    read.push_back(cost.read);
  }
  return Growing{.open = NamesOf(GrowingParts(open)),
                 .read = NamesOf(GrowingParts(read))};
}

void ExpectGrowing(Flaw flaw, const Growing &expected) {
  auto function = std::make_unique<FlawedFunction>(flaw);
  ASSERT_OK_AND_ASSIGN(Growing found, GrowingPartsOf(*function));
  EXPECT_EQ(found.open, expected.open);
  EXPECT_EQ(found.read, expected.read);
  // In a process of its own, as those of refold run.
  ASSERT_OK_AND_ASSIGN(
      found, GrowingPartsOf(Isolated(Functions(std::move(function)), 1, 0)[0]));
  EXPECT_EQ(found.read.empty(), expected.read.empty()) << found.read;
  // What is read of an input comes in pieces, which may add steps.
  EXPECT_TRUE(absl::EndsWith(found.read, expected.read)) << found.read;
}

TEST(ReadCostMeterTest, AConstantCostDoesNotGrow) {
  ExpectGrowing(Flaw::kNone, {});
  ExpectGrowing(Flaw::kSearches, {});
}

TEST(ReadCostMeterTest, EachWayToGrowIsFound) {
  {
    SCOPED_TRACE("decodes all before");
    ExpectGrowing(Flaw::kDecodesAllBefore,
                  {.open = "", .read = "steps, copied bytes, input bytes"});
  }
  {
    SCOPED_TRACE("looks at each");
    ExpectGrowing(Flaw::kLooksAtEach, {.open = "", .read = "steps"});
  }
  {
    SCOPED_TRACE("reads all");
    ExpectGrowing(Flaw::kReadsAll,
                  {.open = "", .read = "copied bytes, memory, input bytes"});
  }
  {
    SCOPED_TRACE("keeps all");
    ExpectGrowing(Flaw::kKeepsAll, {.open = "", .read = "memory"});
  }
  {
    SCOPED_TRACE("copies all");
    ExpectGrowing(Flaw::kCopiesAll,
                  {.open = "", .read = "copied bytes, memory"});
  }
}

TEST(ReadCostMeterTest, AComparisonIsFound) {
  ExpectGrowing(Flaw::kComparesAll,
                {.open = "copied bytes, memory", .read = "copied bytes"});
}

TEST(ReadCostMeterTest, OpeningThatGrowsIsFound) {
  FlawedFunction function(Flaw::kOpensAll);
  ASSERT_OK_AND_ASSIGN(Growing found, GrowingPartsOf(function));
  EXPECT_EQ(found.open, "copied bytes, memory, input bytes");
  EXPECT_EQ(found.read, "");
}

// The allocator may give a little more than was asked for, if that much is left
// of what was freed before. No proof: the allocator is no part of refold.
TEST(WorkMeterTest, CountsTheMemoryThatWasAskedFor) {
  constexpr size_t kBytes = 4000;
  auto most_memory = [] {
    StartWork();
    std::vector<uint8_t> wanted(kBytes);
    // So that the compiler does not leave it out.
    std::span<volatile uint8_t> bytes = wanted;
    bytes[0] = 1;
    return WorkSoFar().most_memory;
  };
  auto larger = std::make_unique<std::vector<uint8_t>>(kBytes + 16);
  // Keeps the larger one from being joined with what is free behind it.
  std::vector<uint8_t> behind(kBytes);
  larger.reset();
  EXPECT_EQ(most_memory(), kBytes);
}

TEST(WorkMeterTest, FollowsMemoryThatMoves) {
  StartWork();
  void *memory = std::malloc(100);
  ASSERT_NE(memory, nullptr);
  memory = std::realloc(memory, 5000);
  ASSERT_NE(memory, nullptr);
  std::free(memory);
  EXPECT_EQ(WorkSoFar().most_memory, 5000);
  memory = std::calloc(10, 600);
  EXPECT_EQ(WorkSoFar().most_memory, 6000);
  std::free(memory);
}

}  // namespace
}  // namespace refold
