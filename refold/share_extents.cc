// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/share_extents.h"

#include <linux/fs.h>
#include <sys/ioctl.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "bedrock/fd_raw.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/manifest.h"
#include "refold/hash.h"

namespace refold {
namespace {

// No file system here has larger blocks, and a request has to begin with one.
constexpr uint64_t kBlock = uint64_t{64} << 10;
// The most that btrfs takes at once.
constexpr uint64_t kLargest = uint64_t{16} << 20;

struct Shared {
  uint64_t size = 0;
  // Why it is 0, if it is not that the bytes differ.
  int error = 0;
};

// Gives `size` bytes of `file` at `offset` the extents of those of `other` at
// `other_offset`, if they are the same. It may do less.
Shared ShareRange(const bedrock::FileDescriptor &file, uint64_t offset,
                  const bedrock::FileDescriptor &other, uint64_t other_offset,
                  uint64_t size) {
  constexpr size_t kHead = sizeof(struct file_dedupe_range);
  alignas(struct file_dedupe_range)
      std::array<char, kHead + sizeof(struct file_dedupe_range_info)>
          request{};
  auto head = bedrock::Load<struct file_dedupe_range>(request);
  head.src_offset = other_offset;
  head.src_length = size;
  head.dest_count = 1;
  struct file_dedupe_range_info info = {};
  info.dest_fd = bedrock::FdAccess::Get(file);
  info.dest_offset = offset;
  std::span<char> info_bytes = std::span(request).subspan(kHead);
  bedrock::Store(std::span(request).first(kHead), head);
  bedrock::Store(info_bytes, info);
  absl::Status status =
      bedrock::syscalls::ioctl_named(other, "FIDEDUPERANGE", FIDEDUPERANGE,
                                     request.data())
          .status();
  if (!status.ok()) {
    return {.size = 0, .error = bedrock::CarriedErrno(status)};
  }
  info = bedrock::Load<struct file_dedupe_range_info>(info_bytes);
  if (info.status < 0) return {.size = 0, .error = -info.status};
  if (info.status != FILE_DEDUPE_RANGE_SAME) return {};
  return {.size = info.bytes_deduped, .error = 0};
}

// Whether the file system will not do it for any file.
bool IsUnknownRequest(int error) {
  constexpr std::array kUnknown = {ENOTTY, EOPNOTSUPP, ENOSYS};
  return absl::c_linear_search(kUnknown, error);
}

}  // namespace

ExtentSharer::ExtentSharer(const Tree &tree) {
  for (const Tree::Node &node : tree.nodes) {
    if (node.inode.shares != 0) ++groups_[node.inode.shares].left;
  }
}

void ExtentSharer::Start(const bedrock::FileDescriptor &file,
                         const Inode &inode, size_t node) {
  if (group_ != nullptr && group_->left == 0) groups_.erase(group_number_);
  group_ = nullptr;
  if (inode.shares == 0) return;
  if (!is_possible_.has_value()) {
    // A request for no bytes, which fails only where there are no such
    // requests.
    is_possible_ = ShareRange(file, 0, file, 0, 0).error == 0;
  }
  if (!*is_possible_) return;
  group_number_ = inode.shares;
  group_ = &groups_[inode.shares];
  --group_->left;
  node_ = node;
  data_ = inode.data.has_value()
              ? *inode.data
              : std::vector<Stretch>{{.offset = 0, .size = inode.size}};
  next_ = 0;
  matches_.clear();
  used_.clear();
  new_.clear();
}

void ExtentSharer::Add(uint64_t offset, std::span<const uint8_t> bytes) {
  if (group_ == nullptr) return;
  while (!bytes.empty() && next_ < data_.size()) {
    const Stretch &stretch = data_[next_];
    uint64_t stretch_end = stretch.offset + stretch.size;
    uint64_t begin = std::max(offset, stretch.offset);
    // What is left of the block at `begin`.
    uint64_t end = std::min((begin / kBlock + 1) * kBlock, stretch_end);
    if (begin - offset >= bytes.size()) return;
    bytes = bytes.subspan(static_cast<size_t>(begin - offset));
    std::span<const uint8_t> part = bytes.first(
        static_cast<size_t>(std::min<uint64_t>(bytes.size(), end - begin)));
    if (begin == std::max(begin / kBlock * kBlock, stretch.offset)) {
      block_ = begin;
      hash_ = Blake3();
    }
    hash_.Update(part);
    offset = begin + part.size();
    bytes = bytes.subspan(part.size());
    if (offset == end) EndBlock(end);
    if (offset == stretch_end) ++next_;
  }
}

void ExtentSharer::EndBlock(uint64_t end) {
  Hash hash = std::bit_cast<std::array<Hash, 4>>(hash_.Digest())[0];
  uint64_t size = end - block_;
  auto has = [&](const Place &place) {
    auto found = group_->hashes.find(place);
    return found != group_->hashes.end() && found->second == hash;
  };
  if (!matches_.empty()) {
    Match &last = matches_.back();
    if (last.offset + last.size == block_ &&
        has({.node = last.from.node, .offset = last.from.offset + last.size})) {
      last.size += size;
      return;
    }
  }
  std::optional<Place> from;
  if (auto found = group_->places.find(hash); found != group_->places.end()) {
    Place same = {.node = found->second.node, .offset = block_};
    if (has(same)) {
      from = same;
    } else if (used_.insert(found->second).second) {
      // Only once: a block that is there many times, such as one of zeros,
      // would else get an extent of its own each time.
      from = found->second;
    }
  }
  if (from.has_value()) {
    matches_.push_back({.offset = block_, .size = size, .from = *from});
  } else {
    new_.emplace_back(hash, block_);
  }
}

absl::Status ExtentSharer::Share(const bedrock::FileDescriptor &file,
                                 Opener open) {
  if (group_ == nullptr) return absl::OkStatus();
  std::optional<bedrock::FileDescriptor> other;
  std::optional<size_t> opened;
  for (Match match : matches_) {
    if (opened != match.from.node) {
      ASSIGN_OR_RETURN(other, open(match.from.node));
      opened = match.from.node;
    }
    while (match.size != 0) {
      // It was opened for the first match at the latest.
      // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
      Shared shared = ShareRange(file, match.offset, *other, match.from.offset,
                                 std::min(match.size, kLargest));
      if (IsUnknownRequest(shared.error)) {
        is_possible_ = false;
        groups_.clear();
        group_ = nullptr;
        return absl::OkStatus();
      }
      if (shared.size == 0) break;
      match.offset += shared.size;
      match.from.offset += shared.size;
      match.size -= std::min(match.size, shared.size);
    }
  }
  if (group_->left == 0) return absl::OkStatus();
  for (const auto &[hash, offset] : new_) {
    Place place = {.node = node_, .offset = offset};
    group_->places.insert_or_assign(hash, place);
    group_->hashes.emplace(place, hash);
  }
  return absl::OkStatus();
}

}  // namespace refold
