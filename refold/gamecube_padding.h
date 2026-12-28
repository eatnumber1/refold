// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes between the files of a GameCube disc. They look random, but
// Nintendo's mastering tools made them with a generator that begins anew at
// each 32 KiB of the disc, from the disc's id and the number of that stretch.
// So they can be made again instead of being stored.
//
// Written from Dolphin's description of the RVZ format (docs/WiaAndRvz.md, CC0)
// and the seed's formula in nod (MIT or Apache 2.0). Stored discs depend on
// each bit of what is made here: it may never change.
#ifndef REFOLD_GAMECUBE_PADDING_H_
#define REFOLD_GAMECUBE_PADDING_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"
#include "refold/core/bytes.h"

namespace refold {

// The generator begins anew at each multiple of this.
inline constexpr size_t kPaddingStretch = size_t{1} << 15;

// The seed of the disc whose first bytes are `header`: of its id and its number
// in a set of discs.
inline constexpr size_t kPaddingSeedBytes = 7;
uint32_t PaddingSeed(std::span<const uint8_t, kPaddingSeedBytes> header);

// The padding of the stretch `number`, which begins at number *
// kPaddingStretch.
void MakePadding(uint32_t seed, uint32_t number,
                 std::span<uint8_t, kPaddingStretch> out);

// The padding of one disc. It keeps the stretch that it made last, as many
// short pieces may lie in one. Several threads may use it.
class DiscPadding {
 public:
  explicit DiscPadding(uint32_t seed) : seed_(seed) {}

  // What a disc has from `offset` on.
  void Read(uint64_t offset, std::span<uint8_t> out) const;

 private:
  uint32_t seed_;
  mutable absl::Mutex mutex_;
  mutable std::optional<uint64_t> number_ ABSL_GUARDED_BY(mutex_);
  mutable std::array<uint8_t, kPaddingStretch> stretch_ ABSL_GUARDED_BY(mutex_);
};

// `size` bytes of `padding` from `offset` on. It must outlive them.
std::unique_ptr<const Bytes> PaddingBytes(const DiscPadding &padding,
                                          uint64_t offset, uint64_t size);

}  // namespace refold

#endif  // REFOLD_GAMECUBE_PADDING_H_
