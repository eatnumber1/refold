// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What is calculated of a read against the steps that it does. No proofs: how
// many steps a function does depends on what it reads.
#include "refold/read_time.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/archive_functions.h"
#include "refold/computing.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/core/testonly/answers.h"
#include "refold/core/testonly/memory_bytes.h"
#include "refold/file_bytes.h"
#include "refold/form_works.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_writer.h"
#include "refold/rar3_format.h"
#include "refold/store.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/fake_jpeg.h"
#include "refold/testonly/fake_zip.h"
#include "refold/testonly/own.h"
#include "refold/testonly/read_cost.h"
#include "refold/xz_blocks.h"

namespace refold {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::DoubleNear;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;
using Reads = FormWork::Reads;

// Objects, and how they are made.
class Objects {
 public:
  absl::StatusOr<ObjectId> Keep(std::unique_ptr<const Bytes> bytes) {
    ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
    auto [object, is_new] = objects_.try_emplace(id);
    if (is_new) object->second.bytes = std::move(bytes);
    return id;
  }
  absl::StatusOr<ObjectId> Make(std::string_view function, const Made &made) {
    std::vector<ObjectId> inputs;
    for (std::unique_ptr<const Bytes> &input : InputsOf(made)) {
      ASSIGN_OR_RETURN(inputs.emplace_back(), Keep(std::move(input)));
    }
    const Function *found = FindFunction(function);
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     OpenOwning(*found, made.parameters, InputsOf(made)));
    ASSIGN_OR_RETURN(ObjectId id, Keep(std::move(bytes)));
    Object &object = objects_.at(id);
    object.function = found;
    object.parameters = made.parameters;
    object.inputs = std::move(inputs);
    return id;
  }
  absl::StatusOr<HowMade> operator()(const ObjectId &id) const {
    const Object &object = objects_.at(id);
    return HowMade{.function = object.function,
                   .parameters = object.parameters,
                   .inputs = object.inputs,
                   .bytes = object.bytes.get()};
  }

 private:
  struct Object {
    std::unique_ptr<const Bytes> bytes;
    const Function *function = nullptr;
    std::string parameters;
    std::vector<ObjectId> inputs;
  };
  std::map<ObjectId, Object> objects_;
};

// The most steps that a read is said to take: each takes a nanosecond, and
// nothing is done at the same time.
absl::StatusOr<double> CalculatedSteps(const Objects &objects,
                                       const ObjectId &id) {
  std::vector<FormWork> works(FormWorks().begin(), FormWorks().end());
  for (FormWork &work : works) work.nanoseconds = 1;
  ReadTimes times(objects, {.cores = 1}, works);
  ASSIGN_OR_RETURN(double seconds, times.Slowest(id));
  return seconds * 1e9;
}

// The most of some reads, as the store does them. One is where a part ends.
absl::StatusOr<double> CountedSteps(const Function &function, const Made &made,
                                    auto inputs) {
  std::vector<double> places = {0.1, 0.3, 0.5, 0.7, 0.9};
  {
    ASSIGN_OR_RETURN(std::vector<std::unique_ptr<const Bytes>> opened,
                     inputs());
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> object,
                     function.Open(made.parameters, Borrow(opened)));
    ASSIGN_OR_RETURN(std::vector<uint64_t> parts,
                     object->PartsFrom(object->size() / 2, 1));
    if (!parts.empty()) {
      places.push_back((static_cast<double>(parts[0]) + 0.5) /
                       static_cast<double>(object->size()));
    }
  }
  uint64_t steps = 0;
  for (double place : places) {
    ASSIGN_OR_RETURN(std::vector<std::unique_ptr<const Bytes>> opened,
                     inputs());
    ASSIGN_OR_RETURN(ReadCost cost,
                     MeasureRead(function, made.parameters, Borrow(opened),
                                 place, kPartBytes));
    steps = std::max(steps, cost.read.steps);
  }
  return static_cast<double>(steps);
}

const FormWork &WorkOf(std::string_view function) {
  auto work = std::ranges::find(FormWorks(), function, &FormWork::function);
  EXPECT_NE(work, FormWorks().end()) << function;
  return *work;
}

TEST(FormWorksTest, HasEachFunctionOfNormalMode) {
  for (const auto &function : FunctionsHere()) {
    if (!function->is_deep()) WorkOf(NameOf(*function));
  }
}

// What the pictures are made of: enough blocks that opening them is little.
constexpr uint32_t kSide = 640;
constexpr uint32_t kSmallSide = 100;
// More than one read makes.
constexpr size_t kThumbnails = 60;
constexpr uint32_t kWidth = 4 * kSide;
constexpr uint32_t kHeight = 2 * kSide;
constexpr int kCoarse = 5;
constexpr int kFine = 90;
constexpr int kFinest = 100;
constexpr double kSomeNoise = 30;
constexpr double kMuchNoise = 300;

// Bytes of a form, how they are made, and others made from them.
class ReadTimesTest : public testing::Test {
 protected:
  // Sound is quick to pack, and has several chunks.
  ObjectId MakeSound(size_t times) {
    auto form = std::ranges::find(CostForms(), "Adpcm", &Form::name);
    absl::StatusOr<Made> made = form->make(times);
    EXPECT_THAT(made, IsOk());
    return ValueOrFailure(all_.Make(form->function, *made));
  }
  std::string BytesOf(const ObjectId &id) {
    return ValueOrFailure(ReadAll(*ValueOrFailure(all_(id)).bytes));
  }
  // Has the object made from an .xz file with these groups.
  void Pack(const ObjectId &id, std::span<const uint64_t> groups) {
    absl::StatusOr<bedrock::FileDescriptor> file =
        OpenBytes("", testing::TempDir());
    ASSERT_THAT(file, IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<Computing> computing,
                         Computing::Create());
    ASSERT_THAT(WriteXzBlocks(*computing, *ValueOrFailure(all_(id)).bytes,
                              groups, *file),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<const Bytes> packed,
                         BorrowFile(*file));
    ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*packed));
    ASSERT_THAT(
        all_.Make("unxz 1", {.parameters = "", .inputs = {std::move(bytes)}}),
        IsOkAndHolds(id));
  }
  double Slowest(const ObjectId &id, size_t cores) {
    return ValueOrFailure(ReadTimes(all_, {.cores = cores}).Slowest(id));
  }

  static constexpr size_t kAnyCores = 1'000'000;
  Objects all_;
};

// One chunk needs several of what is below it.
TEST_F(ReadTimesTest, SeveralCoresMakeTheChunksBelowAtOnceAndNotTheOneAbove) {
  ObjectId sound = MakeSound(1);
  const FormOnForm &form = CostFormsOnForms().front();
  ASSERT_OK_AND_ASSIGN(Made made, form.make(BytesOf(sound)));
  ASSERT_OK_AND_ASSIGN(ObjectId id, all_.Make(form.function, made));
  double one = Slowest(id, 1);
  double two = Slowest(id, 2);
  double many = Slowest(id, kAnyCores);
  EXPECT_LT(two, one);
  EXPECT_LT(many, two);
  EXPECT_GT(two, one / 2);
  EXPECT_GT(many, 0);
}

// The first scan is made from all chunks below. The store checks whole parts of
// these, so what is made from one of them needs the beginning of the next too,
// and that was begun long ago for another.
// No proof, and none tried: that what is calculated is enough is proven
// (Cost.lean), but how much too much it is depends on the photo.
TEST_F(ReadTimesTest, WhatTwoOfThemNeedIsBegunWhenTheFirstNeedsIt) {
  constexpr JpegPackOptions kOptions = {.usual_chunk = 300'000};
  constexpr FakeJpeg kPicture = {.width = 2400,
                                 .height = 1600,
                                 .quality = kFine,
                                 .noise = kSomeNoise,
                                 .is_progressive = true};
  ASSERT_OK_AND_ASSIGN(Made scans, JpegScansOf(kPicture, 1, kOptions));
  ASSERT_OK_AND_ASSIGN(Made below, JpegPackOf(scans.inputs[0], 1, kOptions));
  ASSERT_THAT(all_.Make("jpeg-pack 5", below), IsOk());
  ASSERT_OK_AND_ASSIGN(ObjectId id, all_.Make("jpeg-scans 1", scans));
  EXPECT_LT(Slowest(id, kAnyCores), Slowest(id, 1) / 2);
}

TEST_F(ReadTimesTest, AFunctionTakesWhatWasMeasured) {
  ObjectId sound = MakeSound(1);
  double usual = Slowest(sound, 1);
  EXPECT_THAT(ReadTimes(all_, {.cores = 1,
                               .takes = {{.function = "sound 2", .times = 3}}})
                  .Slowest(sound),
              IsOkAndHolds(DoubleNear(3 * usual, 1e-9)));
}

TEST_F(ReadTimesTest, SeveralObjectsAreReadOneAfterAnother) {
  ObjectId first = MakeSound(1);
  ObjectId second = MakeSound(2);
  ASSERT_OK_AND_ASSIGN(
      ObjectId both,
      all_.Make("join 1", {.parameters = "",
                           .inputs = {BytesOf(first), BytesOf(second)}}));
  EXPECT_GT(Slowest(both, kAnyCores), 1.5 * Slowest(first, kAnyCores));
}

TEST_F(ReadTimesTest, LargePartsAreMadeOneAfterAnother) {
  constexpr uint64_t kSize = (uint64_t{16} << 20) + 1;
  auto slowest = [&](uint64_t block) {
    ObjectId id =
        ValueOrFailure(all_.Keep(InMemory(std::string(2 * kSize, 'a'))));
    std::vector<uint64_t> groups(2 * kSize / block, block);
    Pack(id, groups);
    return Slowest(id, kAnyCores);
  };
  double whole = slowest(2 * kSize);
  EXPECT_GT(slowest(kSize), 0.99 * whole);
}

TEST_F(ReadTimesTest, WhatSaysHowToMakeAChunkIsReadToo) {
  ObjectId sound = MakeSound(1);
  double before = Slowest(sound, kAnyCores);
  ASSERT_OK_AND_ASSIGN(HowMade how, all_(sound));
  ObjectId record = how.inputs.back();
  std::array groups = {uint64_t{BytesOf(record).size()}};
  Pack(record, groups);
  // It is one block, so it is made once for all.
  EXPECT_DOUBLE_EQ(Slowest(sound, kAnyCores),
                   before + Slowest(record, kAnyCores));
}

TEST_F(ReadTimesTest, WhatIsReadToOpenAnObjectCounts) {
  auto form = std::ranges::find(CostForms(), "Gcz", &Form::name);
  ASSERT_OK_AND_ASSIGN(Made made, form->make(1));
  ASSERT_OK_AND_ASSIGN(ObjectId id, all_.Make(form->function, made));
  double before = Slowest(id, kAnyCores);
  ASSERT_OK_AND_ASSIGN(HowMade how, all_(id));
  ObjectId record = how.inputs[1];
  std::array groups = {uint64_t{BytesOf(record).size()}};
  Pack(record, groups);
  EXPECT_DOUBLE_EQ(Slowest(id, kAnyCores), before + Slowest(record, kAnyCores));
}

TEST_F(ReadTimesTest, WhatSaysHowToMakeOneChunkIsReadBesidesTheTable) {
  ObjectId sound = MakeSound(64);
  double before = Slowest(sound, kAnyCores);
  ASSERT_OK_AND_ASSIGN(HowMade how, all_(sound));
  ObjectId record = how.inputs.back();
  uint64_t size = BytesOf(record).size();
  // The table is at the end.
  std::array groups = {size - size / 2, size / 2};
  Pack(record, groups);
  // To open the sound takes one of the blocks, and the first chunk the other.
  EXPECT_GT(Slowest(sound, kAnyCores),
            before + 1.9 * Slowest(record, kAnyCores));
}

// The store reads whole parts of what is below, so that it can check them. The
// first and the last are read by themselves.
TEST_F(ReadTimesTest, WhatIsCheckedIsReadInThreeCalls) {
  ObjectId sound = MakeSound(64);
  uint64_t size = BytesOf(sound).size();
  ASSERT_GT(size, 3 * kPartBytes);
  ASSERT_OK_AND_ASSIGN(
      ObjectId rest,
      all_.Make("slice 1", {.parameters = SliceParameters(
                                kPartBytes / 2, size - kPartBytes / 2),
                            .inputs = {BytesOf(sound)}}));
  EXPECT_GT(Slowest(rest, kAnyCores), 1.9 * Slowest(sound, kAnyCores));
}

// What is below goes first, and all that is needed at once. What alone takes
// too long goes too.
TEST_F(ReadTimesTest, NamesWhatIsTooSlow) {
  ObjectId sound = MakeSound(1);
  const FormOnForm &form = CostFormsOnForms().front();
  ASSERT_OK_AND_ASSIGN(Made made, form.make(BytesOf(sound)));
  ASSERT_OK_AND_ASSIGN(ObjectId id, all_.Make(form.function, made));
  auto too_slow = [&](double seconds) {
    return ReadTimes(all_, {.seconds = seconds, .playing_seconds = seconds})
        .TooSlow(id);
  };
  double whole = Slowest(id, 4);
  EXPECT_THAT(too_slow(whole), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(too_slow(0.999 * whole),
              IsOkAndHolds(UnorderedElementsAre(sound)));
  EXPECT_THAT(too_slow(0), IsOkAndHolds(UnorderedElementsAre(sound, id)));
}

// The record says how much a chunk needs before its contents.
TEST_F(ReadTimesTest, OnlyAChunkWithAWindowNeedsWhatIsBeforeIt) {
  auto slowest = [&](const Made &made, std::optional<uint64_t> window) {
    ObjectId id = ValueOrFailure(all_.Make("rar4-pack 3", made));
    ObjectId contents = ValueOrFailure(all_(id)).inputs.front();
    std::vector<uint64_t> groups;
    for (uint64_t left = BytesOf(contents).size(); left > 0;) {
      groups.push_back(std::min(left, uint64_t{1} << 19));
      left -= groups.back();
    }
    Pack(contents, groups);
    std::vector<FormWork> works(FormWorks().begin(), FormWorks().end());
    for (FormWork &work : works) {
      if (window.has_value() && work.has_window_in_record) {
        work.window = *window;
        work.has_window_in_record = false;
      }
    }
    return ValueOrFailure(ReadTimes(all_, {.cores = 1}, works).Slowest(id));
  };
  auto text = std::ranges::find(CostForms(), "Rar4Pack", &Form::name);
  ASSERT_OK_AND_ASSIGN(Made with_window, text->make_whole());
  EXPECT_GT(slowest(with_window, {}), slowest(with_window, 0));

  std::mt19937 random(1);
  std::string noise(size_t{3} << 20, '\0');
  for (char &byte : noise) byte = static_cast<char>(random());
  ASSERT_OK_AND_ASSIGN(Made alone, CostFormsOnForms()[1].make(noise));
  EXPECT_LT(slowest(alone, {}), slowest(alone, kRar3Window));
  EXPECT_DOUBLE_EQ(slowest(alone, {}), slowest(alone, 0));
}

// What is below may stay then.
TEST_F(ReadTimesTest, NamesWhatAloneIsTooSlow) {
  ObjectId sound = MakeSound(1);
  const FormOnForm &form = CostFormsOnForms()[1];
  ASSERT_EQ(form.function, "rar4-pack 3");
  ASSERT_OK_AND_ASSIGN(Made made, form.make(BytesOf(sound)));
  Objects raw;
  ASSERT_OK_AND_ASSIGN(ObjectId id, raw.Make(form.function, made));
  ASSERT_OK_AND_ASSIGN(double alone,
                       ReadTimes(raw, {.cores = kAnyCores}).Slowest(id));
  ASSERT_THAT(all_.Make(form.function, made), IsOkAndHolds(id));
  double limit = 0.999 * alone;
  ReadTimes times(all_, {.seconds = limit, .playing_seconds = limit});
  EXPECT_THAT(times.TooSlow(id), IsOkAndHolds(UnorderedElementsAre(id)));
}

class ReadTimeTest : public testing::TestWithParam<Form> {};

TEST_P(ReadTimeTest, IsWhatItTakes) {
  const Form &form = GetParam();
  if (WorkOf(form.function).reads == Reads::kThrough) {
    GTEST_SKIP() << "It has no work of its own.";
  }
  std::vector<Made> objects;
  ASSERT_OK_AND_ASSIGN(objects.emplace_back(), form.make(1));
  if (form.make_whole != nullptr) {
    ASSERT_OK_AND_ASSIGN(objects.emplace_back(), form.make_whole());
  }
  for (const Made &made : objects) {
    Objects all;
    ASSERT_OK_AND_ASSIGN(ObjectId id, all.Make(form.function, made));
    ASSERT_OK_AND_ASSIGN(double calculated, CalculatedSteps(all, id));
    ASSERT_OK_AND_ASSIGN(
        double counted,
        CountedSteps(
            *FindFunction(form.function), made,
            [&]() -> absl::StatusOr<std::vector<std::unique_ptr<const Bytes>>> {
              return InputsOf(made);
            }));
    EXPECT_GE(calculated, counted);
    // More would refuse what is fast enough. Of small chunks it
    // does not matter. rar4-pack takes more steps, but quicker
    // ones, for contents that repeat than for these.
    double most = form.function == "rar4-pack 3" ? 10 : 4;
    if (counted > 2e7) EXPECT_LE(calculated, most * counted);
    if (&made != &objects.back()) continue;
    // Else a machine that takes as long would seem to be fast enough.
    EXPECT_GE(calculated * WorkOf(form.function).nanoseconds * 1e-9,
              form.reference_seconds);
  }
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadTimeTest, testing::ValuesIn(CostForms()),
                         [](const testing::TestParamInfo<Form> &form) {
                           return std::string(form.param.name);
                         });

class ReadTimeOfFormOnFormTest : public testing::TestWithParam<FormOnForm> {};

TEST_P(ReadTimeOfFormOnFormTest, IsWhatItTakes) {
  const FormOnForm &form = GetParam();
  ASSERT_OK_AND_ASSIGN(Made made_below, form.make_below());
  Objects all;
  ASSERT_OK_AND_ASSIGN(ObjectId below, all.Make(form.below, made_below));
  ASSERT_OK_AND_ASSIGN(HowMade contents, all(below));
  ASSERT_OK_AND_ASSIGN(std::string bytes, ReadAll(*contents.bytes));
  ASSERT_OK_AND_ASSIGN(Made made, form.make(bytes));
  ASSERT_OK_AND_ASSIGN(ObjectId id, all.Make(form.function, made));
  ASSERT_OK_AND_ASSIGN(double calculated, CalculatedSteps(all, id));
  ASSERT_OK_AND_ASSIGN(
      double counted,
      CountedSteps(
          *FindFunction(form.function), made,
          [&]() -> absl::StatusOr<std::vector<std::unique_ptr<const Bytes>>> {
            std::vector<std::unique_ptr<const Bytes>> inputs = InputsOf(made);
            ASSIGN_OR_RETURN(inputs[0], OpenOwning(*FindFunction(form.below),
                                                   made_below.parameters,
                                                   InputsOf(made_below)));
            return inputs;
          }));
  EXPECT_GE(calculated, counted);
  EXPECT_LE(calculated, 4 * counted);
}

INSTANTIATE_TEST_SUITE_P(Forms, ReadTimeOfFormOnFormTest,
                         testing::ValuesIn(CostFormsOnForms()),
                         [](const testing::TestParamInfo<FormOnForm> &form) {
                           return std::string(form.param.name);
                         });

class Random {
 public:
  size_t Below(size_t most) { return numbers_() % most; }
  char Letter(size_t letters) {
    return static_cast<char>('a' + Below(letters));
  }

 private:
  // The same each time, so that a failure comes again.
  // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp)
  std::mt19937 numbers_{1};
};

void ExpectEnoughIsCalculated(std::string_view function, const Made &made) {
  Objects all;
  ASSERT_OK_AND_ASSIGN(ObjectId id, all.Make(function, made));
  ASSERT_OK_AND_ASSIGN(double calculated, CalculatedSteps(all, id));
  ASSERT_OK_AND_ASSIGN(
      double counted,
      CountedSteps(
          *FindFunction(function), made,
          [&]() -> absl::StatusOr<std::vector<std::unique_ptr<const Bytes>>> {
            return InputsOf(made);
          }));
  EXPECT_GE(calculated, counted);
}

// Contents that may be slow to pack, each in its own way: runs of the first two
// letters, with other bytes between them, all of it again and again.
struct Kind {
  std::string_view name;
  // Any of so many letters, or `first` of a hundred times the first one.
  size_t letters = 2;
  size_t first = 0;
  // Up to so many letters at once, and then up to so many random bytes.
  size_t run = 1;
  size_t gap = 0;
  // It comes again after so many bytes, if not 0.
  size_t period = 0;
  // Another byte after up to so many, if not 0, so that long matches end.
  size_t change = 0;
};

std::string ContentsOf(const Kind &kind, size_t size) {
  constexpr size_t kHundred = 100;
  constexpr size_t kBytes = 256;
  Random random;
  size_t once = kind.period == 0 ? size : kind.period;
  std::string text;
  while (text.size() < once) {
    for (size_t i = random.Below(kind.run) + 1; i > 0; --i) {
      bool is_first = random.Below(kHundred) < kind.first;
      text += is_first ? 'a' : random.Letter(kind.letters);
    }
    if (kind.gap == 0) continue;
    for (size_t i = random.Below(kind.gap); i > 0; --i) {
      text += random.Letter(kBytes);
    }
  }
  text.resize(once);
  while (text.size() < size) text += text.substr(0, size - text.size());
  if (kind.change == 0) return text;
  for (size_t i = 0; i < size; i += random.Below(kind.change) + 1) {
    text[i] = random.Letter(kBytes);
  }
  return text;
}

constexpr Kind kKinds[] = {
    {.name = "Same", .letters = 1},
    {.name = "Two"},
    {.name = "TwoUneven", .first = 30},
    {.name = "TwoVeryUneven", .first = 80},
    {.name = "TwoBetweenFew", .first = 30, .run = 16, .gap = 3},
    {.name = "TwoBetweenMany", .run = 16, .gap = 16},
    {.name = "Four", .letters = 4},
    {.name = "Sixteen", .letters = 16},
    {.name = "Random", .letters = 200},
    {.name = "AfterThree", .letters = 200, .period = 3},
    {.name = "AfterMany", .letters = 200, .period = 300},
    {.name = "AfterWindow", .letters = 200, .period = 32'000},
    {.name = "AfterMebibyte", .letters = 200, .period = 1'000'000},
    {.name = "AlmostAgain", .letters = 200, .period = 1'000, .change = 400},
    {.name = "PairAlmostAgain", .period = 5, .change = 800},
    {.name = "Runs", .letters = 3, .first = 99}};

class ReadTimeOfContentsTest
    : public testing::TestWithParam<std::tuple<CostPacker, Kind>> {};

// These are the worst of some 1,400 that were tried. No proof: the search for
// matches is code of others, preflate's, and does another amount of work for
// each contents.
// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(ReadTimeOfContentsTest, IsNotLessThanItTakes) {
  constexpr size_t kSize = size_t{2} << 20;
  const auto &[form, kind] = GetParam();
  absl::StatusOr<Made> packed = PackWith(form, ContentsOf(kind, kSize));
  if (absl::IsNotFound(packed.status())) GTEST_SKIP() << packed.status();
  ASSERT_OK_AND_ASSIGN(Made made, std::move(packed));
  ExpectEnoughIsCalculated(form.function, made);
}

// NOLINTNEXTLINE(modernize-type-traits): the macro is so.
INSTANTIATE_TEST_SUITE_P(
    Forms, ReadTimeOfContentsTest,
    testing::Combine(testing::ValuesIn(CostPackers()),
                     testing::ValuesIn(kKinds)),
    [](const testing::TestParamInfo<std::tuple<CostPacker, Kind>> &one) {
      return absl::StrCat(std::get<0>(one.param).name,
                          std::get<1>(one.param).name);
    });

// Pictures of which a chunk takes much for what it has, each in its own way.
struct PictureKind {
  std::string_view name;
  FakeJpeg picture = {};
  // So many of them are in the file.
  size_t times = 1;
};

// Without noise nearly all blocks have one number or a few.
std::vector<PictureKind> PictureKinds() {
  return {{.name = "Photo",
           .picture = {.width = kSide, .height = kSide, .quality = kFine}},
          {.name = "Thumbnails",
           .picture = {.width = kSmallSide,
                       .height = kSmallSide,
                       .quality = kFine,
                       .noise = kSomeNoise},
           .times = kThumbnails},
          {.name = "Flat",
           .picture = {.width = kSide,
                       .height = kSide,
                       .quality = kCoarse,
                       .noise = 0}},
          {.name = "FlatGrey",
           .picture = {.width = kWidth,
                       .height = kHeight,
                       .components = 1,
                       .quality = kCoarse,
                       .noise = 0}},
          {.name = "Grey",
           .picture = {.width = kWidth,
                       .height = kHeight,
                       .components = 1,
                       .is_grey = true}},
          {.name = "GreyWithOwnCodes",
           .picture = {.width = kWidth,
                       .height = kHeight,
                       .is_grey = true,
                       .has_own_codes = true}},
          {.name = "Loud",
           .picture = {.width = kSide,
                       .height = kSide,
                       .quality = kFinest,
                       .noise = kMuchNoise}},
          {.name = "LoudAndCoarse",
           .picture = {.width = kSide,
                       .height = kSide,
                       .quality = kCoarse,
                       .noise = kMuchNoise,
                       .has_own_codes = true}},
          {.name = "EndsOnly",
           .picture = {.width = kSide, .height = kSide, .has_ends_only = true}},
          {.name = "LoudEndsOnly",
           .picture = {.width = kSide,
                       .height = kSide,
                       .noise = kSomeNoise,
                       .has_ends_only = true}}};
}

class ReadTimeOfPicturesTest
    : public testing::TestWithParam<std::tuple<JpegLevel, PictureKind>> {};

// The worst of some 200 that were tried. No proof: the models have loops that
// end where a number is found, and what those take is not known to a prover.
// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(ReadTimeOfPicturesTest, IsNotLessThanItTakes) {
  const auto &[level, kind] = GetParam();
  std::string function = NameOf(*JpegPackFunctionOf(level));
  std::string file;
  for (size_t i = 0; i < kind.times; ++i) file += MakeJpeg(kind.picture);
  ASSERT_OK_AND_ASSIGN(Made made,
                       JpegPackOf(file, kind.times, {.level = level}));
  ExpectEnoughIsCalculated(function, made);
}

// NOLINTNEXTLINE(modernize-type-traits): the macro is so.
INSTANTIATE_TEST_SUITE_P(
    Forms, ReadTimeOfPicturesTest,
    testing::Combine(testing::Values(JpegLevel::kQuick, JpegLevel::kSmall),
                     testing::ValuesIn(PictureKinds())),
    [](const testing::TestParamInfo<std::tuple<JpegLevel, PictureKind>> &one) {
      return absl::StrCat(
          std::get<0>(one.param) == JpegLevel::kSmall ? "Small" : "Quick",
          std::get<1>(one.param).name);
    });

class ReadTimeOfScansTest : public testing::TestWithParam<PictureKind> {};

// No proof: tried none, as for ReadTimeOfPicturesTest: the coding has loops of
// a length that no prover here knows.
// NOLINTNEXTLINE(misc-override-with-different-visibility): the macro does it.
TEST_P(ReadTimeOfScansTest, IsNotLessThanItTakes) {
  FakeJpeg picture = GetParam().picture;
  picture.is_progressive = true;
  ASSERT_OK_AND_ASSIGN(Made made, JpegScansOf(picture, GetParam().times, {}));
  ExpectEnoughIsCalculated("jpeg-scans 1", made);
}

// NOLINTNEXTLINE(modernize-type-traits): the macro is so.
INSTANTIATE_TEST_SUITE_P(Forms, ReadTimeOfScansTest,
                         testing::ValuesIn(PictureKinds()),
                         [](const testing::TestParamInfo<PictureKind> &kind) {
                           return std::string(kind.param.name);
                         });

}  // namespace
}  // namespace refold
