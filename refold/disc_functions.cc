// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/disc_functions.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/chd_reader.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/subchannel_codec.h"

namespace refold {
namespace {

constexpr size_t kNumberBytes = 8;

uint64_t NumberOf(std::span<const uint8_t> bytes) {
  uint64_t number = 0;
  for (size_t i = bytes.size(); i > 0; --i) number = number << 8 | bytes[i - 1];
  return number;
}

class ChdImage : public Bytes {
 public:
  ChdImage(ChdReader chd, uint64_t offset, uint64_t size)
      : offset_(offset), size_(size), chd_(std::move(chd)) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size_, offset, out.size()));
    absl::MutexLock lock(mutex_);
    return chd_.Read(offset_ + offset, out);
  }

 private:
  uint64_t offset_;
  uint64_t size_;
  // It keeps the hunk that it decoded last.
  mutable absl::Mutex mutex_;
  mutable ChdReader chd_ ABSL_GUARDED_BY(mutex_);
};

class ChdImageOpener : public Function {
 public:
  std::string_view name() const override { return "chd-image"; }
  uint32_t version() const override { return 1; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || parameters.size() != 2 * kNumberBytes) {
      return absl::DataLossError("a damaged recipe for a piece of a CHD");
    }
    std::span<const uint8_t> numbers = bedrock::BlobOf(parameters);
    uint64_t offset = NumberOf(numbers.first(kNumberBytes));
    uint64_t size = NumberOf(numbers.subspan(kNumberBytes));
    ASSIGN_OR_RETURN(ChdReader chd, ChdReader::Open(std::move(inputs[0])));
    RETURN_IF_ERROR(CheckRange(chd.image_bytes(), offset, size));
    return std::make_shared<ChdImage>(std::move(chd), offset, size);
  }
};

class Subchannel : public Bytes {
 public:
  explicit Subchannel(SubchannelReader reader)
      : size_(reader.size()), reader_(std::move(reader)) {}

  uint64_t size() const override { return size_; }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    absl::MutexLock lock(mutex_);
    return reader_.Read(offset, out);
  }

 private:
  uint64_t size_;
  // It keeps the block that it decoded last.
  mutable absl::Mutex mutex_;
  mutable SubchannelReader reader_ ABSL_GUARDED_BY(mutex_);
};

class SubchannelOpener : public Function {
 public:
  std::string_view name() const override { return "subchannel"; }
  uint32_t version() const override { return 1; }

  absl::StatusOr<std::shared_ptr<const Bytes>> Open(
      std::string_view parameters,
      std::vector<std::shared_ptr<const Bytes>> inputs) const override {
    if (inputs.size() != 1 || !parameters.empty()) {
      return absl::DataLossError("a damaged recipe for subchannel data");
    }
    ASSIGN_OR_RETURN(SubchannelReader reader,
                     SubchannelReader::Open(std::move(inputs[0])));
    return std::make_shared<Subchannel>(std::move(reader));
  }
};

}  // namespace

std::shared_ptr<const Function> ChdImageFunction() {
  return std::make_shared<ChdImageOpener>();
}

std::string ChdImageParameters(uint64_t offset, uint64_t size) {
  std::string parameters;
  for (uint64_t number : {offset, size}) {
    for (size_t i = 0; i < kNumberBytes; ++i) {
      parameters.push_back(static_cast<char>(number >> (8 * i) & 0xFF));
    }
  }
  return parameters;
}

std::shared_ptr<const Function> SubchannelFunction() {
  return std::make_shared<SubchannelOpener>();
}

}  // namespace refold
