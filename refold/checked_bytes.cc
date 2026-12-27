// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/checked_bytes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

class CheckedBytes : public Bytes {
 public:
  CheckedBytes(std::shared_ptr<const Bytes> bytes, const ObjectId &id,
               PartChecker checker, std::shared_ptr<PartCache> cache,
               std::string source)
      : bytes_(std::move(bytes)),
        id_(id),
        checker_(std::move(checker)),
        cache_(std::move(cache)),
        source_(std::move(source)) {}

  uint64_t size() const override { return bytes_->size(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    while (!out.empty()) {
      size_t done = 0;
      if (uint64_t whole = WholeParts(offset, out.size()); whole > 0) {
        done = static_cast<size_t>(whole);
        std::span<uint8_t> parts = out.first(done);
        RETURN_IF_ERROR(bytes_->ReadAt(offset, parts));
        RETURN_IF_ERROR(CheckParts(offset / kPartBytes, parts));
      } else {
        ASSIGN_OR_RETURN(PartCache::Part part, PartAt(offset / kPartBytes));
        std::span<const uint8_t> data =
            std::span(*part).subspan(static_cast<size_t>(offset % kPartBytes));
        done = std::min(data.size(), out.size());
        absl::c_copy(data.first(done), out.begin());
      }
      offset += done;
      out = out.subspan(done);
    }
    return absl::OkStatus();
  }

 private:
  // How many of the `count` bytes from `offset` are whole parts right there.
  uint64_t WholeParts(uint64_t offset, uint64_t count) const {
    if (offset % kPartBytes != 0) return 0;
    if (offset + count == size()) return count;
    return count - count % kPartBytes;
  }

  absl::Status CheckParts(uint64_t part, std::span<const uint8_t> data) const {
    for (; !data.empty(); ++part) {
      std::span<const uint8_t> one =
          data.first(std::min(data.size(), kPartBytes));
      absl::Status status = checker_.Check(part, one);
      if (absl::IsDataLoss(status)) {
        return absl::DataLossError(
            absl::StrCat(status.message(), " than the original: ", source_));
      }
      RETURN_IF_ERROR(status);
      data = data.subspan(one.size());
    }
    return absl::OkStatus();
  }

  absl::StatusOr<PartCache::Part> PartAt(uint64_t number) const {
    uint64_t offset = number * kPartBytes;
    auto part_size =
        static_cast<size_t>(std::min<uint64_t>(kPartBytes, size() - offset));
    // One of another size was read when these bytes had another: they have
    // changed since, and are checked again.
    if (PartCache::Part part = cache_->Find(id_, number);
        part != nullptr && part->size() == part_size) {
      return part;
    }
    std::vector<uint8_t> data(part_size);
    RETURN_IF_ERROR(bytes_->ReadAt(offset, data));
    RETURN_IF_ERROR(CheckParts(number, data));
    auto part = std::make_shared<const std::vector<uint8_t>>(std::move(data));
    cache_->Keep(id_, number, part);
    return part;
  }

  std::shared_ptr<const Bytes> bytes_;
  ObjectId id_;
  PartChecker checker_;
  std::shared_ptr<PartCache> cache_;
  std::string source_;
};

}  // namespace

std::optional<size_t> PartCache::IndexOf(const ObjectId &id,
                                         uint64_t number) const {
  auto found = absl::c_find_if(places_, [&](const Place &place) {
    return place.number == number && place.id == id;
  });
  if (found == places_.end()) return std::nullopt;
  return static_cast<size_t>(std::distance(places_.begin(), found));
}

PartCache::Part PartCache::Find(const ObjectId &id, uint64_t number) {
  absl::MutexLock lock(mutex_);
  std::optional<size_t> index = IndexOf(id, number);
  if (!index.has_value()) return nullptr;
  auto found = places_.begin() + static_cast<std::ptrdiff_t>(*index);
  std::rotate(found, std::next(found), places_.end());
  return places_.back().part;
}

void PartCache::Keep(const ObjectId &id, uint64_t number, Part part) {
  absl::MutexLock lock(mutex_);
  // Another thread may have read it at the same time.
  if (IndexOf(id, number).has_value()) return;
  if (places_.size() >= most_) places_.erase(places_.begin());
  places_.push_back({.id = id, .number = number, .part = std::move(part)});
}

std::shared_ptr<const Bytes> CheckEachRead(std::shared_ptr<const Bytes> bytes,
                                           const ObjectId &id,
                                           PartChecker checker,
                                           std::shared_ptr<PartCache> cache,
                                           std::string source) {
  return std::make_shared<CheckedBytes>(std::move(bytes), id,
                                        std::move(checker), std::move(cache),
                                        std::move(source));
}

}  // namespace refold
