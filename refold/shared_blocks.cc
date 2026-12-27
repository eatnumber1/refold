// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/shared_blocks.h"

#include <cstdint>
#include <iterator>
#include <utility>

#include "absl/synchronization/mutex.h"

namespace refold {

uint64_t SharedBlocks::NewOwner() {
  absl::MutexLock lock(mutex_);
  return owners_++;
}

SharedBlocks::Block SharedBlocks::Find(uint64_t owner, uint64_t index) {
  absl::MutexLock lock(mutex_);
  auto places = places_.find(owner);
  if (places == places_.end()) return nullptr;
  auto place = places->second.find(index);
  if (place == places->second.end()) return nullptr;
  kept_.splice(kept_.end(), kept_, place->second);
  return place->second->block;
}

void SharedBlocks::Keep(uint64_t owner, uint64_t index, Block block) {
  absl::MutexLock lock(mutex_);
  TakeOut(owner, index);
  bytes_ += block->size();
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
    bytes_ -= kept->block->size();
    kept_.erase(kept);
  }
  places_.erase(places);
}

void SharedBlocks::TakeOut(uint64_t owner, uint64_t index) {
  auto places = places_.find(owner);
  if (places == places_.end()) return;
  auto place = places->second.find(index);
  if (place == places->second.end()) return;
  bytes_ -= place->second->block->size();
  kept_.erase(place->second);
  places->second.erase(place);
  if (places->second.empty()) places_.erase(places);
}

}  // namespace refold
