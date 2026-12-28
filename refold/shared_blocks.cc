// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_blocks.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/synchronization/mutex.h"

namespace refold {

uint64_t SharedBlocks::NewOwner() {
  absl::MutexLock lock(mutex_);
  return owners_++;
}

const SharedBlocks::Kept *absl_nullable SharedBlocks::Use(uint64_t owner,
                                                          uint64_t index) {
  auto places = places_.find(owner);
  if (places == places_.end()) return nullptr;
  auto place = places->second.find(index);
  if (place == places->second.end()) return nullptr;
  kept_.splice(kept_.end(), kept_, place->second);
  return &*place->second;
}

std::optional<uint64_t> SharedBlocks::SizeOf(uint64_t owner, uint64_t index) {
  absl::MutexLock lock(mutex_);
  const Kept *kept = Use(owner, index);
  if (kept == nullptr) return std::nullopt;
  return kept->block.size();
}

bool SharedBlocks::Read(uint64_t owner, uint64_t index, uint64_t offset,
                        std::span<uint8_t> out) {
  absl::MutexLock lock(mutex_);
  const Kept *kept = Use(owner, index);
  if (kept == nullptr) return false;
  std::span<const uint8_t> block = kept->block;
  std::ranges::copy(block.subspan(offset, out.size()), out.begin());
  return true;
}

void SharedBlocks::Keep(uint64_t owner, uint64_t index,
                        std::vector<uint8_t> block) {
  absl::MutexLock lock(mutex_);
  TakeOut(owner, index);
  bytes_ += block.size();
  kept_.push_back({.owner = owner, .index = index, .block = std::move(block)});
  places_[owner][index] = std::prev(kept_.end());
  while (bytes_ > most_bytes_ && kept_.size() > 1) {
    TakeOut(kept_.front().owner, kept_.front().index);
  }
}

void SharedBlocks::Drop(uint64_t owner) {
  absl::MutexLock lock(mutex_);
  auto places = places_.find(owner);
  if (places == places_.end()) return;
  for (const auto &[index, kept] : places->second) {
    bytes_ -= kept->block.size();
    kept_.erase(kept);
  }
  places_.erase(places);
}

void SharedBlocks::TakeOut(uint64_t owner, uint64_t index) {
  auto places = places_.find(owner);
  if (places == places_.end()) return;
  auto place = places->second.find(index);
  if (place == places->second.end()) return;
  bytes_ -= place->second->block.size();
  kept_.erase(place->second);
  places->second.erase(place);
  if (places->second.empty()) places_.erase(places);
}

}  // namespace refold
