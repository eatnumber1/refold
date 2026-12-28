// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which opened objects read which others, so that none ever reads itself, by
// way of any number of others: such a read would not end.
#ifndef REFOLD_READ_ORDER_H_
#define REFOLD_READ_ORDER_H_

#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/synchronization/mutex.h"

namespace refold {

// Any number of threads may use this at once.
class ReadOrder {
 public:
  // One object. It must be longer there than what it reads and what reads it
  // here.
  class Place {
   public:
    Place() = default;
    Place(const Place &) = delete;
    Place &operator=(const Place &) = delete;

   private:
    friend class ReadOrder;
    // More than that of each that it reads.
    uint64_t rank_ = 0;
    // And how often each does.
    absl::flat_hash_map<Place *absl_nonnull, size_t> readers_;
  };

  // That one object reads another, for as long as this is there.
  class Edge {
   public:
    Edge() = default;
    ~Edge();
    Edge(Edge &&other) noexcept;
    Edge &operator=(Edge &&other) noexcept;

    // Whether it is of two objects.
    explicit operator bool() const { return order_ != nullptr; }

   private:
    friend class ReadOrder;
    Edge(ReadOrder &order, Place &reader, Place &read)
        : order_(&order), reader_(&reader), read_(&read) {}

    ReadOrder *absl_nullable order_ = nullptr;
    Place *absl_nullable reader_ = nullptr;
    Place *absl_nullable read_ = nullptr;
  };

  ReadOrder() = default;
  ReadOrder(const ReadOrder &) = delete;
  ReadOrder &operator=(const ReadOrder &) = delete;

  // An empty one if `read` is `reader`, or reads it by way of others. If `read`
  // has a lower rank than `reader`, that takes no longer the more there are.
  Edge Add(Place &reader, Place &read);

 private:
  absl::Mutex mutex_;
};

}  // namespace refold

#endif  // REFOLD_READ_ORDER_H_
