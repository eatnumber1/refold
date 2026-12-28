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
  CheckedBytes(std::unique_ptr<const Bytes> bytes, const ObjectId &id,
               PartChecker checker, PartCache &cache, std::string source)
      : bytes_(std::move(bytes)),
        id_(id),
        checker_(std::move(checker)),
        cache_(cache),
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
        uint64_t number = offset / kPartBytes;
        auto begin = static_cast<size_t>(offset % kPartBytes);
        done = std::min(PartSize(number) - begin, out.size());
        RETURN_IF_ERROR(ReadPart(number, begin, out.first(done)));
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

  size_t PartSize(uint64_t number) const {
    return static_cast<size_t>(
        std::min<uint64_t>(kPartBytes, size() - number * kPartBytes));
  }

  // Fills `out` with bytes of the part `number` from `begin`, which it has.
  absl::Status ReadPart(uint64_t number, size_t begin,
                        std::span<uint8_t> out) const {
    // One of another size was read when these bytes had another: they have
    // changed since, and are checked again.
    if (cache_.Read(id_, number, PartSize(number), begin, out)) {
      return absl::OkStatus();
    }
    std::vector<uint8_t> part(PartSize(number));
    RETURN_IF_ERROR(bytes_->ReadAt(number * kPartBytes, part));
    RETURN_IF_ERROR(CheckParts(number, part));
    absl::c_copy(std::span(part).subspan(begin, out.size()), out.begin());
    cache_.Keep(id_, number, std::move(part));
    return absl::OkStatus();
  }

  std::unique_ptr<const Bytes> bytes_;
  ObjectId id_;
  PartChecker checker_;
  PartCache &cache_;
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

bool PartCache::Read(const ObjectId &id, uint64_t number, size_t size,
                     size_t begin, std::span<uint8_t> out) {
  absl::MutexLock lock(mutex_);
  std::optional<size_t> index = IndexOf(id, number);
  if (!index.has_value() || places_[*index].part.size() != size) return false;
  auto found = places_.begin() + static_cast<std::ptrdiff_t>(*index);
  std::rotate(found, std::next(found), places_.end());
  absl::c_copy(std::span(places_.back().part).subspan(begin, out.size()),
               out.begin());
  return true;
}

void PartCache::Keep(const ObjectId &id, uint64_t number,
                     std::vector<uint8_t> part) {
  absl::MutexLock lock(mutex_);
  // Another thread may have read it at the same time.
  if (IndexOf(id, number).has_value()) return;
  if (places_.size() >= most_) places_.erase(places_.begin());
  places_.push_back({.id = id, .number = number, .part = std::move(part)});
}

std::unique_ptr<const Bytes> CheckEachRead(std::unique_ptr<const Bytes> bytes,
                                           const ObjectId &id,
                                           PartChecker checker,
                                           PartCache &cache,
                                           std::string source) {
  return std::make_unique<CheckedBytes>(
      std::move(bytes), id, std::move(checker), cache, std::move(source));
}

}  // namespace refold
