// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What files were packed as: their contents with the filters of RAR 3 and 4
// done over them.
#ifndef REFOLD_RAR3_RAW_H_
#define REFOLD_RAR3_RAW_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "refold/core/bytes.h"
#include "refold/rar3_filter_calls.h"
#include "refold/rar3_filters.h"

namespace refold {

// As many as the decoder has at once.
inline constexpr size_t kRar3MostFiltersTogether = 32;

// Filters over the same bytes, in the order in which they are undone.
struct Rar3FilterGroup {
  // Of all contents.
  uint64_t begin = 0;
  uint64_t length = 0;
  // Of its file.
  uint32_t offset = 0;
  std::vector<Rar3FilterUse> uses;
};

// Finds them in the calls of files that follow one another. They do not
// overlap, and each is within its file. A call that the decoder would refuse
// makes none.
class Rar3FilterGroups {
 public:
  // The next file, whose contents are `size` bytes from `begin` on.
  void Begin(uint64_t begin, uint64_t size, bool solid);
  // A call with `place` bytes before it. The error is that of
  // Rar3FilterCalls.
  absl::Status Add(std::span<const uint8_t> call, uint64_t place);

  const std::vector<Rar3FilterGroup> &groups() const { return groups_; }

 private:
  Rar3FilterCalls calls_;
  uint64_t begin_ = 0;
  uint64_t end_ = 0;
  std::vector<Rar3FilterGroup> groups_;
};

// Turns the contents of a group into what was packed for them.
void ApplyRar3Filters(const Rar3FilterGroup &group, std::vector<uint8_t> &data);

// Bytes that were packed otherwise than the filters say.
struct Rar3Patch {
  uint64_t begin = 0;
  std::vector<uint8_t> bytes;
};

// Appends what makes `raw` of `made`, which are as long and begin at `begin`.
void AppendRar3Patches(uint64_t begin, std::span<const uint8_t> made,
                       std::span<const uint8_t> raw,
                       std::vector<Rar3Patch> &patches);

// Fills `out` with what was packed for the contents from `offset` on. Neither
// `groups` nor `patches` overlap, and both are in their order.
absl::Status ReadRar3Raw(const Bytes &contents,
                         std::span<const Rar3FilterGroup> groups,
                         std::span<const Rar3Patch> patches, uint64_t offset,
                         std::span<uint8_t> out);

}  // namespace refold

#endif  // REFOLD_RAR3_RAW_H_
