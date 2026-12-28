// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls of filters in a file that RAR 3 or 4 packed.
#ifndef REFOLD_RAR3_FILTER_CALLS_H_
#define REFOLD_RAR3_FILTER_CALLS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/core/encoding.h"
#include "refold/rar3_filters.h"

namespace refold {

// Whether a filter can be run: not longer than what RAR has room for, and with
// registers that make sense.
bool IsRight(const Rar3FilterUse &filter);

// A call is its flags, 0 to 2 bytes for its size, and the rest. How many bytes
// the first two have, by the flags, and how many it has in all, by those bytes.
size_t Rar3FilterCallHead(uint8_t flags);
size_t Rar3FilterCallSize(std::span<const uint8_t> head);

// Reads the calls of a file, and of the solid ones after it, in their order: a
// program is there only where it is used first.
class Rar3FilterCalls {
 public:
  // Before a file that is not solid.
  void Forget();

  // What `call`, at a place with `unpacked` bytes before it, wants.
  // kUnimplemented for a program that is not RAR's own, and else kDataLoss.
  absl::StatusOr<Rar3FilterUse> Read(std::span<const uint8_t> call,
                                     uint64_t unpacked);

  // What later calls hang on, for a checkpoint, and the same back.
  void Save(std::string &state) const;
  absl::Status Restore(Decoder &state);

 private:
  struct Program {
    Rar3FilterKind kind = Rar3FilterKind::kE8;
    uint32_t last_length = 0;
  };
  std::vector<Program> programs_;
  size_t last_ = 0;
};

}  // namespace refold

#endif  // REFOLD_RAR3_FILTER_CALLS_H_
