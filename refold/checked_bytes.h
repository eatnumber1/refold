// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object of which no byte is given out before it was checked against the id.
#ifndef REFOLD_CHECKED_BYTES_H_
#define REFOLD_CHECKED_BYTES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "refold/core/bytes.h"
#include "refold/core/hash_tree.h"
#include "refold/core/recipe.h"

namespace refold {

// Parts of objects that were read for less than all of them, so that many small
// reads do not make and check one part as often. Any number of threads may use
// it at once.
class PartCache {
 public:
  explicit PartCache(size_t parts) : most_(parts) {}
  // Fills `out` with the bytes of the part from `begin`, which it has. False if
  // the part is not there, or has not `size` bytes.
  bool Read(const ObjectId &id, uint64_t number, size_t size, size_t begin,
            std::span<uint8_t> out);
  // Only one that was checked. The one that was used least lately goes.
  void Keep(const ObjectId &id, uint64_t number, std::vector<uint8_t> part);

 private:
  struct Place {
    ObjectId id;
    uint64_t number = 0;
    std::vector<uint8_t> part;
  };
  std::optional<size_t> IndexOf(const ObjectId &id, uint64_t number) const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  size_t most_;
  absl::Mutex mutex_;
  // The one that was used last is the last.
  std::vector<Place> places_ ABSL_GUARDED_BY(mutex_);
};

// The object `id`, whose bytes `bytes` should be. A read is an error unless
// each part that it needs was checked by `checker`: kDataLoss, with `source`,
// which says where the bytes come from, if a part is wrong. It reads whole
// parts, so at most two more than were asked for. `cache` must outlive it.
std::unique_ptr<const Bytes> CheckEachRead(std::unique_ptr<const Bytes> bytes,
                                           const ObjectId &id,
                                           PartChecker checker,
                                           PartCache &cache,
                                           std::string source);

}  // namespace refold

#endif  // REFOLD_CHECKED_BYTES_H_
