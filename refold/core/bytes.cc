// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/bytes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"

namespace refold {
namespace {

class SliceBytes : public Bytes {
 public:
  SliceBytes(const Bytes &whole, uint64_t offset, uint64_t size)
      : whole_(whole), offset_(offset), size_(size) {}

  uint64_t size() const override { return size_; }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    return whole_.ReadAt(offset_ + offset, out);
  }

 private:
  const Bytes &whole_;
  uint64_t offset_;
  uint64_t size_;
};

}  // namespace

Bytes::~Bytes() = default;

absl::StatusOr<std::vector<uint64_t>> Bytes::PartsFrom(uint64_t /*offset*/,
                                                       size_t /*most*/) const {
  return std::vector<uint64_t>();
}

bool InRange(uint64_t size, uint64_t offset, uint64_t count) {
  return offset <= size && count <= size - offset;
}

absl::Status CheckRange(uint64_t size, uint64_t offset, uint64_t count) {
  if (InRange(size, offset, count)) return absl::OkStatus();
  return absl::OutOfRangeError(absl::StrCat(count, " bytes at offset ", offset,
                                            " of an object of ", size));
}

absl::StatusOr<std::unique_ptr<const Bytes>> Slice(const Bytes &whole,
                                                   uint64_t offset,
                                                   uint64_t size) {
  RETURN_IF_ERROR(CheckRange(whole.size(), offset, size));
  return std::make_unique<SliceBytes>(whole, offset, size);
}

std::vector<const Bytes *absl_nonnull> Borrowed(
    std::span<const std::shared_ptr<const Bytes>> inputs) {
  std::vector<const Bytes *absl_nonnull> borrowed;
  borrowed.reserve(inputs.size());
  for (const std::shared_ptr<const Bytes> &input : inputs) {
    borrowed.push_back(input.get());
  }
  return borrowed;
}

std::shared_ptr<const Bytes> Keeping(
    std::unique_ptr<const Bytes> bytes,
    std::vector<std::shared_ptr<const Bytes>> inputs) {
  // `bytes` goes before what it reads.
  return std::shared_ptr<const Bytes>(
      bytes.release(),
      [kept = std::move(inputs)](const Bytes *made) { delete made; });
}

absl::StatusOr<std::shared_ptr<const Bytes>> Slice(
    std::shared_ptr<const Bytes> whole, uint64_t offset, uint64_t size) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> slice,
                   Slice(*whole, offset, size));
  return Keeping(std::move(slice), {std::move(whole)});
}

}  // namespace refold
