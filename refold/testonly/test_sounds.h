// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The CRI ADX files that the pinned FFmpeg made for the tests (sound.bzl).
#ifndef REFOLD_TESTONLY_TEST_SOUNDS_H_
#define REFOLD_TESTONLY_TEST_SOUNDS_H_

#include <cstddef>
#include <string>

#include "absl/status/statusor.h"

namespace refold {

// How long the header of each is, and what comes after the last frame.
inline constexpr size_t kTestAdxHeaderBytes = 36;
inline constexpr size_t kTestAdxEndBytes = 18;

// Of one channel or two.
absl::StatusOr<std::string> ReadTestAdx(size_t channels);

}  // namespace refold

#endif  // REFOLD_TESTONLY_TEST_SOUNDS_H_
