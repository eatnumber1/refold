// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/join.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"

namespace refold {
namespace {

class JoinedBytes : public Bytes {
 public:
  JoinedBytes(std::vector<const Bytes *absl_nonnull> parts,
              std::vector<uint64_t> ends,
              std::vector<std::unique_ptr<const Bytes>> owned)
      : owned_(std::move(owned)),
        parts_(std::move(parts)),
        ends_(std::move(ends)) {}

  uint64_t size() const override { return ends_.empty() ? 0 : ends_.back(); }

  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    RETURN_IF_ERROR(CheckRange(size(), offset, out.size()));
    JoinedRead read = {.offset = offset, .left = out.size()};
    for (size_t part = FindPart(ends_, offset); read.left != 0; ++part) {
      auto [from, count] =
          read.Step(part == 0 ? 0 : ends_[part - 1], ends_[part]);
      size_t taken = static_cast<size_t>(count);
      RETURN_IF_ERROR(parts_[part]->ReadAt(from, out.first(taken)));
      out = out.subspan(taken);
    }
    return absl::OkStatus();
  }

 private:
  // Those of the parts that go with this.
  std::vector<std::unique_ptr<const Bytes>> owned_;
  std::vector<const Bytes *absl_nonnull> parts_;
  // Of each part, where it ends in the whole.
  std::vector<uint64_t> ends_;
};

absl::StatusOr<std::unique_ptr<const Bytes>> JoinParts(
    std::span<const Bytes *absl_nonnull const> parts,
    std::vector<std::unique_ptr<const Bytes>> owned) {
  std::vector<const Bytes *absl_nonnull> joined;
  std::vector<uint64_t> ends;
  uint64_t begin = 0;
  for (const Bytes *part : parts) {
    // An empty part has nothing to read, so nothing of it is needed.
    if (part->size() == 0) continue;
    std::optional<uint64_t> end = EndOfPart(begin, part->size());
    if (!end.has_value()) {
      return absl::OutOfRangeError("The parts of an object are too long");
    }
    joined.push_back(part);
    ends.push_back(*end);
    begin = *end;
  }
  return std::make_unique<JoinedBytes>(std::move(joined), std::move(ends),
                                       std::move(owned));
}

}  // namespace

size_t Middle(PartRange range) {
  return range.first + ((range.last - range.first) / 2);
}

PartRange Narrow(PartRange range, bool middle_ends_beyond_offset) {
  size_t middle = Middle(range);
  if (middle_ends_beyond_offset) return {.first = range.first, .last = middle};
  return {.first = middle + 1, .last = range.last};
}

size_t FindPart(std::span<const uint64_t> ends, uint64_t offset) {
  PartRange range = {.first = 0, .last = ends.size()};
  while (range.first < range.last) {
    range = Narrow(range, ends[Middle(range)] > offset);
  }
  return range.first;
}

std::optional<uint64_t> EndOfPart(uint64_t begin, uint64_t size) {
  if (size > std::numeric_limits<uint64_t>::max() - begin) return std::nullopt;
  return begin + size;
}

JoinedRead::Turn JoinedRead::Step(uint64_t begin, uint64_t end) {
  Turn turn = {.from = offset - begin, .count = std::min(left, end - offset)};
  offset += turn.count;
  left -= turn.count;
  return turn;
}

absl::StatusOr<std::unique_ptr<const Bytes>> Join(
    std::span<const Bytes *absl_nonnull const> parts) {
  return JoinParts(parts, {});
}

absl::StatusOr<std::unique_ptr<const Bytes>> Join(
    std::vector<std::unique_ptr<const Bytes>> parts) {
  std::vector<const Bytes *absl_nonnull> borrowed;
  borrowed.reserve(parts.size());
  for (const std::unique_ptr<const Bytes> &part : parts) {
    borrowed.push_back(part.get());
  }
  return JoinParts(borrowed, std::move(parts));
}

absl::StatusOr<std::shared_ptr<const Bytes>> Join(
    std::vector<std::shared_ptr<const Bytes>> parts) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> joined, Join(Borrowed(parts)));
  return Keeping(std::move(joined), std::move(parts));
}

}  // namespace refold
