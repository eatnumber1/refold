// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who owns the objects that a store opened.
#ifndef REFOLD_OPENED_OBJECTS_H_
#define REFOLD_OPENED_OBJECTS_H_

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"

namespace refold {

// Objects of which each may read those that were added before it. They go in
// the opposite order.
class OpenedObjects {
 public:
  OpenedObjects() = default;
  ~OpenedObjects();
  OpenedObjects(OpenedObjects &&) = default;
  OpenedObjects &operator=(OpenedObjects &&) = delete;

  bool empty() const { return objects_.empty(); }

  // It stays where it is until all of them go.
  const Bytes &Add(std::unique_ptr<const Bytes> object);
  // Slice and Join of what was added before, or outlives all of them.
  absl::StatusOr<const Bytes *absl_nonnull> AddSlice(const Bytes &whole,
                                                     uint64_t offset,
                                                     uint64_t size);
  absl::StatusOr<const Bytes *absl_nonnull> AddJoined(
      std::span<const Bytes *absl_nonnull const> parts);

  // `object`, which may read `inputs`, and owns them from now on.
  static std::unique_ptr<const Bytes> Join(std::unique_ptr<const Bytes> object,
                                           OpenedObjects inputs);
  // The one that was added last, which owns the others from now on.
  static std::unique_ptr<const Bytes> Last(OpenedObjects objects);

 private:
  std::vector<std::unique_ptr<const Bytes>> objects_;
};

// The objects that keep the work of one read for the next (Function::
// keeps_work), those of them that were used last. It lends them, and one that
// is lent stays until nobody has it any more. An object may have others of them
// lent to it. Any number of threads may use this at once.
class KeptObjects {
 public:
  // Keeps this many that are not lent. What is lent does not count, as one that
  // is kept may have any number of the others.
  explicit KeptObjects(size_t most) : most_(most) {}
  // After all that it lent.
  ~KeptObjects() { Clear(); }
  KeptObjects(const KeptObjects &) = delete;
  KeptObjects &operator=(const KeptObjects &) = delete;

  // Lends the object, or gives null if it is not here. Whether each read of it
  // is checked is a part of its name.
  std::unique_ptr<const Bytes> Find(const ObjectId &id, bool is_checked);
  // Lends it at once. It takes the place of one of the same name.
  std::unique_ptr<const Bytes> Keep(const ObjectId &id, bool is_checked,
                                    std::unique_ptr<const Bytes> bytes);
  // None that is here now is found again.
  void Clear();

 private:
  class Lent;
  struct Object {
    ObjectId id;
    bool is_checked = false;
    std::unique_ptr<const Bytes> bytes;
    size_t borrowers = 0;
    bool is_found = true;
  };

  std::unique_ptr<const Bytes> Lend(Object &object)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void GiveBack(Object &object);
  // Takes out what is not lent and is not to stay. It is to go without the
  // mutex: it gives back what it has of this.
  std::list<Object> TakeSpare(size_t most)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  const size_t most_;
  absl::Mutex mutex_;
  // Those used last are at the end.
  std::list<Object> objects_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace refold

#endif  // REFOLD_OPENED_OBJECTS_H_
