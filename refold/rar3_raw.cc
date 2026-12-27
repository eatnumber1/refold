// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar3_raw.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/rar3_filters.h"

namespace refold {
namespace {

// Copies what `bytes`, which begin at `begin`, have of `out`, which begins at
// `offset`.
void CopyInto(uint64_t begin, std::span<const uint8_t> bytes, uint64_t offset,
              std::span<uint8_t> out) {
  uint64_t from = std::max(begin, offset);
  uint64_t to = std::min(begin + bytes.size(), offset + out.size());
  if (from >= to) return;
  std::ranges::copy(bytes.subspan(from - begin, to - from),
                    out.subspan(from - offset).begin());
}

}  // namespace

void Rar3FilterGroups::Begin(uint64_t begin, uint64_t size, bool solid) {
  if (!solid) calls_.Forget();
  begin_ = begin;
  end_ = begin + size;
}

absl::Status Rar3FilterGroups::Add(std::span<const uint8_t> call,
                                   uint64_t place) {
  // As the decoder has it.
  constexpr size_t kMostTogether = 32;
  ASSIGN_OR_RETURN(Rar3FilterUse use, calls_.Read(call, place));
  if (use.length == 0 || use.begin < begin_ || use.begin > end_ ||
      use.length > end_ - use.begin) {
    return absl::OkStatus();
  }
  if (!groups_.empty()) {
    Rar3FilterGroup &last = groups_.back();
    if (use.begin == last.begin && use.length == last.length &&
        last.uses.size() < kMostTogether) {
      last.uses.push_back(use);
      return absl::OkStatus();
    }
    if (use.begin < last.begin + last.length) return absl::OkStatus();
  }
  groups_.push_back({.begin = use.begin,
                     .length = use.length,
                     .offset = static_cast<uint32_t>(use.begin - begin_),
                     .uses = {use}});
  return absl::OkStatus();
}

void ApplyRar3Filters(const Rar3FilterGroup &group,
                      std::vector<uint8_t> &data) {
  for (const Rar3FilterUse &use : std::views::reverse(group.uses)) {
    ApplyRarFilter(use, group.offset, data);
  }
}

void AppendRar3Patches(uint64_t begin, std::span<const uint8_t> made,
                       std::span<const uint8_t> raw,
                       std::vector<Rar3Patch> &patches) {
  // Fewer equal bytes than this between two patches take less than another one.
  constexpr size_t kGap = 4;
  size_t end = 0;
  for (size_t i = 0;; ++i) {
    i = static_cast<size_t>(
        std::ranges::mismatch(made.subspan(i), raw.subspan(i)).in1 -
        made.begin());
    if (i == made.size()) return;
    if (end == 0 || i - end >= kGap) {
      patches.push_back({.begin = begin + i, .bytes = {}});
      end = i;
    }
    std::vector<uint8_t> &bytes = patches.back().bytes;
    std::ranges::copy(raw.subspan(end, i + 1 - end), std::back_inserter(bytes));
    end = i + 1;
  }
}

absl::Status ReadRar3Raw(const Bytes &contents,
                         std::span<const Rar3FilterGroup> groups,
                         std::span<const Rar3Patch> patches, uint64_t offset,
                         std::span<uint8_t> out) {
  RETURN_IF_ERROR(contents.ReadAt(offset, out));
  uint64_t end = offset + out.size();
  auto group =
      std::ranges::partition_point(groups, [&](const Rar3FilterGroup &one) {
        return one.begin + one.length <= offset;
      });
  for (; group != groups.end() && group->begin < end; ++group) {
    std::vector<uint8_t> data(group->length);
    RETURN_IF_ERROR(contents.ReadAt(group->begin, data));
    ApplyRar3Filters(*group, data);
    CopyInto(group->begin, data, offset, out);
  }
  auto patch = std::ranges::partition_point(patches, [&](const Rar3Patch &one) {
    return one.begin + one.bytes.size() <= offset;
  });
  for (; patch != patches.end() && patch->begin < end; ++patch) {
    CopyInto(patch->begin, patch->bytes, offset, out);
  }
  return absl::OkStatus();
}

}  // namespace refold
