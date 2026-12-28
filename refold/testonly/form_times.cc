// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/form_times.h"

#include <time.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

constexpr std::array kPlaces = {0.1, 0.3, 0.5, 0.7, 0.9};
constexpr size_t kRuns = 5;
constexpr size_t kMostRuns = 15;

// In seconds, of this process and of the clock on the wall.
struct OneRead {
  double processor = 0;
  double real = 0;
};

absl::StatusOr<OneRead> Now() {
  absl::StatusOr<timespec> processor =
      // NOLINTNEXTLINE(misc-include-cleaner): <time.h> has it.
      bedrock::syscalls::clock_gettime(CLOCK_PROCESS_CPUTIME_ID);
  if (!processor.ok()) return processor.status();
  absl::StatusOr<timespec> real =
      // NOLINTNEXTLINE(misc-include-cleaner): <time.h> has it.
      bedrock::syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!real.ok()) return real.status();
  return OneRead{
      .processor =
          absl::ToDoubleSeconds(absl::DurationFromTimespec(*processor)),
      .real = absl::ToDoubleSeconds(absl::DurationFromTimespec(*real))};
}

// Of a read of one byte at `place`, by new readers, which have nothing at hand.
absl::StatusOr<OneRead> TimeRead(const Made &made, std::string_view function,
                                 const Made &made_below, std::string_view below,
                                 double place) {
  std::vector<std::unique_ptr<const Bytes>> inputs = InputsOf(made);
  ASSIGN_OR_RETURN(OneRead before, Now());
  if (!below.empty()) {
    ASSIGN_OR_RETURN(inputs[0],
                     OpenOwning(*FindFunction(below), made_below.parameters,
                                InputsOf(made_below)));
  }
  ASSIGN_OR_RETURN(
      std::unique_ptr<const Bytes> object,
      OpenOwning(*FindFunction(function), made.parameters, std::move(inputs)));
  std::array<uint8_t, 1> out{};
  auto offset =
      static_cast<uint64_t>(static_cast<double>(object->size()) * place);
  RETURN_IF_ERROR(object->ReadAt(offset, out));
  ASSIGN_OR_RETURN(OneRead after, Now());
  return OneRead{.processor = after.processor - before.processor,
                 .real = after.real - before.real};
}

}  // namespace

bool AreSteady(std::span<const double> seconds) {
  constexpr double kMostSpread = 1.1;
  return seconds.size() > 1 && seconds[1] <= kMostSpread * seconds[0];
}

absl::StatusOr<ReadSeconds> TimeReads(const Made &made,
                                      std::string_view function,
                                      const Made &made_below,
                                      std::string_view below) {
  OneRead slowest;
  double place = 0;
  for (double tried : kPlaces) {
    ASSIGN_OR_RETURN(OneRead read,
                     TimeRead(made, function, made_below, below, tried));
    if (read.processor > slowest.processor) {
      slowest = read;
      place = tried;
    }
  }
  std::vector<OneRead> reads = {slowest};
  std::vector<double> seconds = {slowest.processor};
  while (seconds.size() < kRuns ||
         (!AreSteady(seconds) && seconds.size() < kMostRuns)) {
    ASSIGN_OR_RETURN(OneRead read,
                     TimeRead(made, function, made_below, below, place));
    reads.push_back(read);
    seconds.push_back(read.processor);
    std::ranges::sort(seconds);
  }
  double real = std::ranges::min_element(reads, {}, &OneRead::processor)->real;
  return ReadSeconds{.processor = std::move(seconds), .real = real};
}

}  // namespace refold
