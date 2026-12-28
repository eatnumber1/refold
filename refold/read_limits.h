// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The limits for reading that a store has of its own, as the text of a file
// that people can read and write:
//
//   open 10s
//   play 5s
//   cores 4
//
// What it leaves out is as ReadLimits has it. They change how files are stored
// from then on, and nothing about how those that are stored are read.
#ifndef REFOLD_READ_LIMITS_H_
#define REFOLD_READ_LIMITS_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace refold {

struct ReadLimits {
  // The longest wait for the first byte at a new place.
  double seconds = 10;
  // The same where some of what the read needs is sound or a film.
  double playing_seconds = 5;
  // On how many cores one read may make chunks at the same time.
  size_t cores = 4;
};

// kInvalidArgument unless both times are over zero and end, and there are 1 to
// 1024 cores.
absl::Status CheckReadLimits(const ReadLimits &limits);
std::string ReadLimitsText(const ReadLimits &limits);
// kInvalidArgument for what is no such text.
absl::StatusOr<ReadLimits> ParseReadLimits(std::string_view text);

}  // namespace refold

#endif  // REFOLD_READ_LIMITS_H_
