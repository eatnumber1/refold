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
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/testonly/cost_forms.h"
#include "refold/testonly/own.h"

namespace refold {
namespace {

constexpr std::array kPlaces = {0.1, 0.3, 0.5, 0.7, 0.9};
constexpr size_t kRuns = 5;
constexpr size_t kMostRuns = 15;

double ProcessorSeconds() {
  timespec now{};
  ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
  return static_cast<double>(now.tv_sec) +
         1e-9 * static_cast<double>(now.tv_nsec);
}

// Of a read of one byte at `place`, by new readers, which have nothing at hand.
absl::StatusOr<double> TimeRead(const Made &made, std::string_view function,
                                const Made &made_below, std::string_view below,
                                double place) {
  std::vector<std::unique_ptr<const Bytes>> inputs = InputsOf(made);
  double start = ProcessorSeconds();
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
  return ProcessorSeconds() - start;
}

}  // namespace

bool AreSteady(std::span<const double> seconds) {
  constexpr double kMostSpread = 1.1;
  return seconds.size() > 1 && seconds[1] <= kMostSpread * seconds[0];
}

absl::StatusOr<std::vector<double>> TimeReads(const Made &made,
                                              std::string_view function,
                                              const Made &made_below,
                                              std::string_view below) {
  double slowest = 0;
  double place = 0;
  for (double tried : kPlaces) {
    ASSIGN_OR_RETURN(double seconds,
                     TimeRead(made, function, made_below, below, tried));
    if (seconds > slowest) {
      slowest = seconds;
      place = tried;
    }
  }
  std::vector<double> seconds = {slowest};
  while (seconds.size() < kRuns ||
         (!AreSteady(seconds) && seconds.size() < kMostRuns)) {
    ASSIGN_OR_RETURN(seconds.emplace_back(),
                     TimeRead(made, function, made_below, below, place));
    std::ranges::sort(seconds);
  }
  return seconds;
}

}  // namespace refold
