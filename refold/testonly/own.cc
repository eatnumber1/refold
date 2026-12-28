// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/own.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/function_set.h"

namespace refold {
namespace {

class Owning : public Bytes {
 public:
  Owning(Functions functions, std::vector<std::unique_ptr<const Bytes>> inputs)
      : functions_(std::move(functions)), inputs_(std::move(inputs)) {}

  const Functions &functions() const { return functions_; }
  absl::Status Open(const Function &function, std::string_view parameters) {
    ASSIGN_OR_RETURN(bytes_, function.Open(parameters, Borrow(inputs_)));
    return absl::OkStatus();
  }

  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return bytes_->ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return bytes_->PartsFrom(offset, most);
  }

 private:
  const Functions functions_;
  const std::vector<std::unique_ptr<const Bytes>> inputs_;
  std::unique_ptr<const Bytes> bytes_;
};

}  // namespace

std::unique_ptr<const Bytes> View(const Bytes &bytes) {
  return *Slice(bytes, 0, bytes.size());
}

std::vector<const Bytes *> Borrow(
    std::span<const std::unique_ptr<const Bytes>> bytes) {
  std::vector<const Bytes *> borrowed;
  for (const auto &one : bytes) borrowed.push_back(one.get());
  return borrowed;
}

absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    const Function &function, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs) {
  auto bytes = std::make_unique<Owning>(Functions(), std::move(inputs));
  RETURN_IF_ERROR(bytes->Open(function, parameters));
  return bytes;
}

absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    std::unique_ptr<const Function> function, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs) {
  return OpenOwning(Functions(std::move(function)), parameters,
                    std::move(inputs));
}

absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    Functions functions, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs) {
  auto bytes =
      std::make_unique<Owning>(std::move(functions), std::move(inputs));
  RETURN_IF_ERROR(bytes->Open(bytes->functions()[0], parameters));
  return bytes;
}

}  // namespace refold
