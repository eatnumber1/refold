// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The C library's comparison of bytes, which clang calls for std::equal, for
// the proofs: crux-llvm has none of its own. It has no branch for each byte,
// which would be a path for each.
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"

namespace refold {

int CompareBytes(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                 size_t size) __asm__("bcmp");

int CompareBytes(const uint8_t *absl_nonnull a, const uint8_t *absl_nonnull b,
                 size_t size) {
  std::span<const uint8_t> left = bedrock::SpanOf(a, size);
  std::span<const uint8_t> right = bedrock::SpanOf(b, size);
  unsigned differs = 0;
#pragma clang loop vectorize(disable) interleave(disable)
  for (size_t i = 0; i < size; ++i) {
    differs |= static_cast<unsigned>(left[i] ^ right[i]);
  }
  return static_cast<int>(differs);
}

}  // namespace refold
