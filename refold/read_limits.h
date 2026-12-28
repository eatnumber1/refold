// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The limits for reading that a store has of its own, as the text of a file
// that people can read and write: "open 10s", "play 5s", "cores 4", and
// "takes sound 2 0.64" for a function that takes 0.64 of the time that it takes
// on the reference machine (docs/performance.md), each in a line.
//
// What it leaves out is as ReadLimits has it. They change how files are stored
// from then on, and nothing about how those that are stored are read.
#ifndef REFOLD_READ_LIMITS_H_
#define REFOLD_READ_LIMITS_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace refold {

// How long a function takes on the machine that is to read the store, by
// refold/testonly/benchmark.h.
struct Takes {
  // With its version.
  std::string function;
  // As often as on the reference machine.
  double times = 1;
};

struct ReadLimits {
  // The longest wait for the first byte at a new place.
  double seconds = 10;
  // The same where some of what the read needs is sound or a film.
  double playing_seconds = 5;
  // On how many cores one read may make chunks at the same time.
  size_t cores = 4;
  // One for each function that was measured.
  std::vector<Takes> takes = {};
};

// Of a function with its version. One that was not measured, while others were,
// is taken to be as slow as the slowest of them.
double TimesOf(const ReadLimits &limits, std::string_view function);

// kInvalidArgument unless both times are over zero and end, and there are 1 to
// 1024 cores, and what a function takes is 0.001 to 1000 times as long.
absl::Status CheckReadLimits(const ReadLimits &limits);
std::string ReadLimitsText(const ReadLimits &limits);
// kInvalidArgument for what is no such text.
absl::StatusOr<ReadLimits> ParseReadLimits(std::string_view text);

}  // namespace refold

#endif  // REFOLD_READ_LIMITS_H_
