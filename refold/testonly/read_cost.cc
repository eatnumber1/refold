// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/read_cost.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/testonly/cost.h"
#include "refold/testonly/work_meter.h"

namespace refold {
namespace {

// Of the object's equal parts, how many are read, and in how many places.
constexpr size_t kParts = 4;
constexpr size_t kPlaces = 4;

// Counts the bytes that are read of it.
class CountedBytes : public Bytes {
 public:
  CountedBytes(const Bytes &bytes, uint64_t &read)
      : bytes_(bytes), read_(read) {}

  uint64_t size() const override { return bytes_.size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    read_ += out.size();
    return bytes_.ReadAt(offset, out);
  }

 private:
  const Bytes &bytes_;
  uint64_t &read_;
};

void TakeLarger(Cost &cost, const Cost &other) {
  cost.steps = std::max(cost.steps, other.steps);
  cost.copied = std::max(cost.copied, other.copied);
  cost.most_memory = std::max(cost.most_memory, other.most_memory);
  cost.input_bytes = std::max(cost.input_bytes, other.input_bytes);
}

}  // namespace

absl::StatusOr<ReadCost> MeasureRead(const Function &function,
                                     std::string_view parameters, Inputs inputs,
                                     double place, size_t bytes) {
  uint64_t input_bytes = 0;
  std::vector<std::unique_ptr<const Bytes>> counted;
  std::vector<const Bytes *absl_nonnull> borrowed;
  for (const Bytes *input : inputs) {
    counted.push_back(std::make_unique<CountedBytes>(*input, input_bytes));
    borrowed.push_back(counted.back().get());
  }
  ReadCost cost;
  StartWork();
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> object,
                   function.Open(parameters, borrowed));
  Work opened = WorkSoFar();
  cost.open = {.steps = opened.steps,
               .copied = opened.copied,
               .most_memory = opened.most_memory,
               .input_bytes = input_bytes};
  cost.object_bytes = object->size();
  auto offset =
      static_cast<uint64_t>(static_cast<double>(cost.object_bytes) * place);
  offset -= offset % bytes;
  std::vector<uint8_t> out(static_cast<size_t>(
      std::min<uint64_t>(bytes, cost.object_bytes - offset)));
  input_bytes = 0;
  StartWork();
  RETURN_IF_ERROR(object->ReadAt(offset, out));
  Work done = WorkSoFar();
  cost.read = {.steps = done.steps,
               .copied = done.copied,
               .most_memory = done.most_memory,
               .input_bytes = input_bytes};
  return cost;
}

absl::StatusOr<ReadCost> MeasureReads(const Function &function,
                                      std::string_view parameters,
                                      Inputs inputs, size_t times) {
  // What is done once in a process, such as making a table, is no cost.
  RETURN_IF_ERROR(MeasureRead(function, parameters, inputs, 0).status());
  ReadCost cost;
  for (size_t read = 0; read < kParts * kPlaces; ++read) {
    size_t part = (times - 1) * (read / kPlaces) / (kParts - 1);
    // In the middle of a quarter of it.
    double place = static_cast<double>(2 * (read % kPlaces) + 1) /
                   static_cast<double>(2 * kPlaces);
    ASSIGN_OR_RETURN(ReadCost one,
                     MeasureRead(function, parameters, inputs,
                                 (static_cast<double>(part) + place) /
                                     static_cast<double>(times)));
    TakeLarger(cost.open, one.open);
    TakeLarger(cost.read, one.read);
    cost.object_bytes = one.object_bytes;
  }
  return cost;
}

std::string GrowingParts(std::span<const Cost> costs) {
  struct Part {
    std::string_view name;
    uint64_t Cost::*number;
    // What three steps more of a binary search, and longer numbers, may take.
    // It is less than a look at each chunk of 32 more.
    uint64_t slack;
  };
  constexpr std::array kNumbers = {
      Part{"steps", &Cost::steps, 20},
      Part{"copied bytes", &Cost::copied, 40},
      Part{"memory", &Cost::most_memory, 40},
      Part{"input bytes", &Cost::input_bytes, 40},
  };
  std::string growing;
  for (const Part &part : kNumbers) {
    uint64_t before = costs.front().*part.number;
    uint64_t after = costs.back().*part.number;
    if (after <= before + part.slack) continue;
    absl::StrAppend(&growing, growing.empty() ? "" : ", ", part.name, " ",
                    before, " to ", after);
  }
  return growing;
}

}  // namespace refold
