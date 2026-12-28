// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_order.h"

#include <cstdint>
#include <utility>
#include <vector>

#include "absl/synchronization/mutex.h"

namespace refold {

ReadOrder::Edge::~Edge() {
  if (order_ == nullptr) return;
  absl::MutexLock lock(order_->mutex_);
  auto reader = read_->readers_.find(reader_);
  if (--reader->second == 0) read_->readers_.erase(reader);
}

ReadOrder::Edge::Edge(Edge &&other) noexcept
    : order_(std::exchange(other.order_, nullptr)),
      reader_(other.reader_),
      read_(other.read_) {}

ReadOrder::Edge &ReadOrder::Edge::operator=(Edge &&other) noexcept {
  std::swap(order_, other.order_);
  std::swap(reader_, other.reader_);
  std::swap(read_, other.read_);
  return *this;
}

ReadOrder::Edge ReadOrder::Add(Place &reader, Place &read) {
  absl::MutexLock lock(mutex_);
  struct Raise {
    Place *place;
    uint64_t rank;
  };
  std::vector<Raise> before;
  std::vector<Raise> next = {{.place = &reader, .rank = read.rank_ + 1}};
  while (!next.empty()) {
    auto [place, rank] = next.back();
    next.pop_back();
    // If `read` reads `reader`, the ranks rise from `reader` to it. So each on
    // the way has at most its rank, is raised, and this comes to it.
    if (place == &read) {
      while (!before.empty()) {
        before.back().place->rank_ = before.back().rank;
        before.pop_back();
      }
      return {};
    }
    if (place->rank_ >= rank) continue;
    before.push_back({.place = place, .rank = place->rank_});
    place->rank_ = rank;
    for (const auto &[above, count] : place->readers_) {
      next.push_back({.place = above, .rank = rank + 1});
    }
  }
  ++read.readers_[&reader];
  return Edge(*this, reader, read);
}

}  // namespace refold
