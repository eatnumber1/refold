// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whatever is linked with this has functions for CD images with a fault: the
// first byte that they give is a wrong one. They stand for any fault that a
// function of refold may have. The linker puts them in place of the true ones
// (--wrap in the BUILD file).
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {
namespace {

class FaultyBytes : public Bytes {
 public:
  explicit FaultyBytes(std::unique_ptr<const Bytes> bytes)
      : bytes_(std::move(bytes)) {}

  uint64_t size() const override { return bytes_->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(bytes_->ReadAt(offset, out));
    if (offset == 0 && !out.empty()) out[0] ^= 1;
    return absl::OkStatus();
  }

 private:
  const std::unique_ptr<const Bytes> bytes_;
};

class FaultyFunction : public Function {
 public:
  explicit FaultyFunction(std::unique_ptr<const Function> function)
      : function_(std::move(function)) {}

  std::string_view name() const override { return function_->name(); }
  uint32_t version() const override { return function_->version(); }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs inputs) const override {
    ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> bytes,
                     function_->Open(parameters, inputs));
    return std::make_unique<FaultyBytes>(std::move(bytes));
  }

 private:
  const std::unique_ptr<const Function> function_;
};

}  // namespace

// The names are those that the linker gives, of CdImageFunction() and
// ChdImageFunction().
std::unique_ptr<const Function> TrueCdImage() __asm__(
    "__real__ZN6refold15CdImageFunctionEv");
std::unique_ptr<const Function> TrueChdImage() __asm__(
    "__real__ZN6refold16ChdImageFunctionEv");
std::unique_ptr<const Function> FaultyCdImage() __asm__(
    "__wrap__ZN6refold15CdImageFunctionEv");
std::unique_ptr<const Function> FaultyChdImage() __asm__(
    "__wrap__ZN6refold16ChdImageFunctionEv");

std::unique_ptr<const Function> FaultyCdImage() {
  return std::make_unique<FaultyFunction>(TrueCdImage());
}
std::unique_ptr<const Function> FaultyChdImage() {
  return std::make_unique<FaultyFunction>(TrueChdImage());
}

}  // namespace refold
