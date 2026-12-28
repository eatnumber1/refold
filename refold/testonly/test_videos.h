// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The H.264 and H.265 streams that pinned programs made for the tests
// (H264_STREAMS and H265_STREAMS in BUILD.bazel).
#ifndef REFOLD_TESTONLY_TEST_VIDEOS_H_
#define REFOLD_TESTONLY_TEST_VIDEOS_H_

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace refold {

// `name` is that of an H.264 stream, or of a file with its extension: of the
// stream "high" there are also high.mkv and high.flv. Those of H.265 always have
// one.
absl::StatusOr<std::vector<uint8_t>> ReadTestVideo(std::string_view name);

// The NAL units of a stream, without the start codes and zeros between them.
std::vector<std::span<const uint8_t>> UnitsOf(std::span<const uint8_t> stream);

}  // namespace refold

#endif  // REFOLD_TESTONLY_TEST_VIDEOS_H_
