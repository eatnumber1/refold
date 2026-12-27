// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The gate that every conversion has to pass: the original and what was rebuilt
// are compared byte for byte, and only that gives the permission to commit.
#ifndef REFOLD_CORE_GATE_H_
#define REFOLD_CORE_GATE_H_

#include <cstdint>
#include <optional>
#include <span>

#include "absl/status/status.h"
#include "refold/core/bytes.h"

namespace refold {

// What the bytes compared so far say.
struct GateState {
  uint64_t compared = 0;
  bool same = true;

  void Step(uint8_t original, uint8_t rebuilt);
  // Whether two objects of these sizes are the same, once all is compared.
  bool Same(uint64_t original_size, uint64_t rebuilt_size) const;
};

struct Comparison;

// That two objects were read from the first byte to the last and are the same.
// Only Compare makes one.
class SameBytes {
 public:
  uint64_t size() const { return size_; }

 private:
  friend Comparison Compare(const Bytes &original, const Bytes &rebuilt,
                            std::span<uint8_t> room);
  explicit SameBytes(uint64_t size) : size_(size) {}

  uint64_t size_;
};

struct Comparison {
  // Set only if both statuses are OK.
  std::optional<SameBytes> same;
  // Why the original could not be read: then nothing is known.
  absl::Status original;
  // Why the rebuilt object could not be read, or kDataLoss if it differs.
  absl::Status rebuilt;
};

// Reads both a block at a time into `room`, which has 2 bytes or more. To
// decide on a commit, `rebuilt` must come from what is on the disk by then, not
// from what was written there.
Comparison Compare(const Bytes &original, const Bytes &rebuilt,
                   std::span<uint8_t> room);

}  // namespace refold

#endif  // REFOLD_CORE_GATE_H_
