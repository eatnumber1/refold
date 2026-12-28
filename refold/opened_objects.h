// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who owns the objects that a store opened.
#ifndef REFOLD_OPENED_OBJECTS_H_
#define REFOLD_OPENED_OBJECTS_H_

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/read_order.h"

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
// keeps_work), those of them that were used last, and any others for as long as
// somebody has them. It lends them, and one that
// is lent stays until nobody has it any more. An object may have others of them
// lent to it. Any number of threads may use this at once.
class KeptObjects {
 public:
  // An object that is lent.
  class Lent;

  // Keeps this many that are not lent. What is lent does not count, as one that
  // is kept may have any number of the others.
  explicit KeptObjects(size_t most) : most_(most) {}
  // After all that it lent.
  ~KeptObjects() { Clear(); }
  KeptObjects(const KeptObjects &) = delete;
  KeptObjects &operator=(const KeptObjects &) = delete;

  // Lends the object, or gives null if it is not here. Whether each read of it
  // is checked is a part of its name.
  std::unique_ptr<Lent> Find(const ObjectId &id, bool is_checked);
  // Lends it at once. It takes the place of one of the same name. One that does
  // not stay goes as soon as nobody has it any more. `place`, if
  // the object has one, goes after it.
  std::unique_ptr<Lent> Keep(const ObjectId &id, bool is_checked, bool stays,
                             std::unique_ptr<const Bytes> bytes,
                             std::unique_ptr<ReadOrder::Place> place = nullptr);
  // None that is here now is found again.
  void Clear();

 private:
  struct Object {
    std::pair<ObjectId, bool> name;
    bool stays = false;
    std::unique_ptr<ReadOrder::Place> place;
    std::unique_ptr<const Bytes> bytes;
    size_t borrowers = 0;
    // Of itself, in lent_ or idle_.
    std::list<Object>::iterator self{};
  };

  std::unique_ptr<Lent> Lend(Object &object)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void GiveBack(Object &object);

  const size_t most_;
  absl::Mutex mutex_;
  // What is taken out of these goes without the mutex: it gives back what it
  // has of this.
  std::list<Object> lent_ ABSL_GUARDED_BY(mutex_);
  // Those used last are at the end.
  std::list<Object> idle_ ABSL_GUARDED_BY(mutex_);
  // Those of both that can be found.
  absl::flat_hash_map<std::pair<ObjectId, bool>, Object *absl_nonnull> found_
      ABSL_GUARDED_BY(mutex_);
};

class KeptObjects::Lent : public Bytes {
 public:
  Lent(KeptObjects &owner, Object &object) : owner_(owner), object_(object) {}
  ~Lent() override;
  Lent(const Lent &) = delete;
  Lent &operator=(const Lent &) = delete;

  uint64_t size() const override { return object_.bytes->size(); }
  absl::Status ReadAt(uint64_t offset, std::span<uint8_t> out) const override {
    return object_.bytes->ReadAt(offset, out);
  }
  absl::StatusOr<std::vector<uint64_t>> PartsFrom(uint64_t offset,
                                                  size_t most) const override {
    return object_.bytes->PartsFrom(offset, most);
  }

  ReadOrder::Place *absl_nullable place() const { return object_.place.get(); }
  // Whoever has this reads the object: `edge` says so for as long.
  void Hold(ReadOrder::Edge edge) { edge_ = std::move(edge); }

 private:
  KeptObjects &owner_;
  Object &object_;
  ReadOrder::Edge edge_;
};

}  // namespace refold

#endif  // REFOLD_OPENED_OBJECTS_H_
