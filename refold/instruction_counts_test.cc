// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How many instructions refold takes to read a byte of each function of normal
// mode, and to pack pictures and videos. read_work_test has what a read may
// take at most, of chunks as large as refold makes them. These are small, and
// their numbers are held from above and below. No proof tried: it is callgrind
// that counts.
#include "bedrock/testonly/instruction_counts.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/functional/function_ref.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/exact_float.h"
#include "refold/jpeg_blocks.h"
#include "refold/jpeg_model.h"
#include "refold/jpeg_quick_model.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

constexpr std::string_view kRead = "Read";
constexpr std::string_view kPack = "Pack";
// Those whose packer runs on the thread that calls it. Others hand their chunks
// to more threads, which are not counted.
constexpr std::array<std::string_view, 4> kPacked = {
    "H264FastPack", "H264Pack", "H265Pack", "H265FastPack"};
constexpr std::string_view kJpegRows = "PackJpegRows";
constexpr std::string_view kJpegQuickRows = "PackJpegQuickRows";

// All that is counted runs in here.
ABSL_ATTRIBUTE_NOINLINE void Counted(absl::FunctionRef<void()> work) { work(); }

void Count(std::string_view operation, absl::FunctionRef<void()> work) {
  bedrock::CountInstructions(operation, [&] { Counted(work); });
}

// Of an object's size. In the middle, where the second half begins, the videos
// have bytes that no model made.
constexpr double kPlace = 0.7;

// By a new reader, which has nothing at hand, of one byte.
void CountRead(std::string_view operation, const Form &form) {
  const Function *function = FindFunction(form.function);
  ASSERT_NE(function, nullptr);
  ASSERT_OK_AND_ASSIGN(Made made, form.make(1));
  std::vector<std::unique_ptr<const Bytes>> inputs = InputsOf(made);
  std::vector<const Bytes *> borrowed = Borrow(inputs);
  auto read = [&] {
    absl::StatusOr<std::unique_ptr<const Bytes>> object =
        function->Open(made.parameters, borrowed);
    CHECK_OK(object);
    std::array<uint8_t, 1> out{};
    auto offset =
        static_cast<uint64_t>(static_cast<double>((*object)->size()) * kPlace);
    CHECK_OK((*object)->ReadAt(offset, out));
  };
  // What is done once in a process, such as making a table, is no cost.
  read();
  Count(operation, read);
}

template <class Model>
void CountJpegRows(std::string_view operation) {
  constexpr uint32_t kTableBits = 12;
  constexpr uint32_t kBlocksAcross = 16;
  constexpr uint32_t kRows = 4;
  constexpr uint64_t kEnough = uint64_t{1} << 20;
  constexpr uint16_t kQuantizer = 8;
  // Of the first number of a block. As in a photo, the numbers are smaller the
  // higher the frequency is.
  constexpr int32_t kMost = 64;
  JpegComponent component = {.across = 1, .down = 1};
  component.quantizers.fill(kQuantizer);
  JpegLayout layout = {.mcus_across = kBlocksAcross,
                       .mcu_rows = kRows,
                       .components = {component}};
  // Odd, so that all numbers below kMost come, far from those before them.
  constexpr int32_t kStep = 37;
  int32_t number = 0;
  std::vector<JpegMcuRow> picture;
  for (uint32_t i = 0; i < kRows; ++i) {
    for (JpegBlock &block : picture.emplace_back(layout).blocks[0]) {
      for (int32_t z = 0; uint8_t place : kJpegZigzag) {
        int32_t most = kMost / ++z;
        number = (number + kStep) % kMost;
        block[place] = static_cast<int16_t>((number % (2 * most)) - most);
      }
    }
  }
  Count(operation, [&] {
    uint64_t numbers_left = kEnough;
    Model model(layout, kTableBits);
    for (JpegMcuRow &row : picture) CHECK(model.Code(row, numbers_left));
    model.Finish();
  });
}

void CountOperation(std::string_view operation) {
  if (operation == kJpegRows) {
    CountJpegRows<JpegModel<ExactFloat>>(operation);
    return;
  }
  if (operation == kJpegQuickRows) {
    CountJpegRows<JpegQuickModel<ExactFloat>>(operation);
    return;
  }
  std::string_view name = operation;
  bool is_read = absl::ConsumePrefix(&name, kRead);
  if (!is_read) ASSERT_TRUE(absl::ConsumePrefix(&name, kPack));
  auto form = std::ranges::find(CostForms(), name, &Form::name);
  ASSERT_NE(form, CostForms().end());
  if (is_read) {
    CountRead(operation, *form);
  } else {
    Count(operation, [&] { CHECK_OK(form->make(1)); });
  }
}

TEST(InstructionCountsTest, EachOperationHasItsNumber) {
  std::vector<std::string> names;
  for (const Form &form : CostForms()) {
    names.push_back(absl::StrCat(kRead, form.name));
  }
  for (std::string_view name : kPacked) {
    names.push_back(absl::StrCat(kPack, name));
  }
  names.emplace_back(kJpegRows);
  names.emplace_back(kJpegQuickRows);
  std::vector<std::string_view> operations(names.begin(), names.end());
  bedrock::ExpectPinnedInstructions(
      {.names = operations,
       .code = {.loop_entry = "refold::(anonymous namespace)::Counted(",
                .test_only = {},
                .trampolines = {},
                .hooks = {}}},
      CountOperation);
}

}  // namespace
}  // namespace refold
