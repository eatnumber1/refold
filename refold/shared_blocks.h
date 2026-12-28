// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The blocks that were made last, of all the objects that a function makes: so
// that what a store holds in memory has one bound, however many objects a read
// goes through.
#ifndef REFOLD_SHARED_BLOCKS_H_
#define REFOLD_SHARED_BLOCKS_H_

#include <cstdint>
#include <list>
#include <optional>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/synchronization/mutex.h"

namespace refold {

class SharedBlocks {
 public:
  // The last block is kept even if it is longer than `most_bytes`.
  explicit SharedBlocks(uint64_t most_bytes) : most_bytes_(most_bytes) {}

  // A number for an object whose blocks are to be kept.
  uint64_t NewOwner();
  // How long the block is, or none if it is not there.
  std::optional<uint64_t> SizeOf(uint64_t owner, uint64_t index);
  // Fills `out` with the bytes of the block from `offset`, which it has. False
  // if it is not there.
  bool Read(uint64_t owner, uint64_t index, uint64_t offset,
            std::span<uint8_t> out);
  void Keep(uint64_t owner, uint64_t index, std::vector<uint8_t> block);
  // The object is gone.
  void Drop(uint64_t owner);

 private:
  // Two readers may make the same block: the first one is taken out.
  void TakeOut(uint64_t owner, uint64_t index)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  struct Kept {
    uint64_t owner;
    uint64_t index;
    std::vector<uint8_t> block;
  };
  // Null if it is not there. Otherwise it is now the one that was used last.
  const Kept *absl_nullable Use(uint64_t owner, uint64_t index)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  const uint64_t most_bytes_;
  absl::Mutex mutex_;
  uint64_t owners_ ABSL_GUARDED_BY(mutex_) = 0;
  uint64_t bytes_ ABSL_GUARDED_BY(mutex_) = 0;
  // Those used last are at the end.
  std::list<Kept> kept_ ABSL_GUARDED_BY(mutex_);
  // Where each is in it, by owner and index. No owner has an empty map.
  using Places = absl::flat_hash_map<uint64_t, std::list<Kept>::iterator>;
  absl::flat_hash_map<uint64_t, Places> places_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace refold

#endif  // REFOLD_SHARED_BLOCKS_H_
