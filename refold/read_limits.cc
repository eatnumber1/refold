// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/read_limits.h"

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/escape.h"
#include "bedrock/status.h"

namespace refold {
namespace {

constexpr std::string_view kOpen = "open";
constexpr std::string_view kPlay = "play";
constexpr std::string_view kCores = "cores";
constexpr size_t kMostCores = 1024;

bool IsWait(double seconds) { return seconds > 0 && std::isfinite(seconds); }

// False for what is none.
bool ParseWait(std::string_view text, double &seconds) {
  absl::Duration wait;
  if (!absl::ParseDuration(text, &wait)) return false;
  seconds = absl::ToDoubleSeconds(wait);
  return true;
}

}  // namespace

absl::Status CheckReadLimits(const ReadLimits &limits) {
  if (!IsWait(limits.seconds) || !IsWait(limits.playing_seconds)) {
    return absl::InvalidArgumentError(
        "A limit for reading is a time over zero, such as 10s");
  }
  if (limits.cores < 1 || limits.cores > kMostCores) {
    return absl::InvalidArgumentError(
        absl::StrCat("A read has 1 to ", kMostCores, " cores"));
  }
  return absl::OkStatus();
}

std::string ReadLimitsText(const ReadLimits &limits) {
  return absl::StrCat(
      kOpen, " ", absl::FormatDuration(absl::Seconds(limits.seconds)), "\n",
      kPlay, " ", absl::FormatDuration(absl::Seconds(limits.playing_seconds)),
      "\n", kCores, " ", limits.cores, "\n");
}

absl::StatusOr<ReadLimits> ParseReadLimits(std::string_view text) {
  ReadLimits limits;
  absl::flat_hash_set<std::string_view> seen;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t\r"), absl::SkipEmpty());
    if (words.empty()) continue;
    bool is_read =
        words.size() == 2 && seen.insert(words[0]).second &&
        ((words[0] == kOpen && ParseWait(words[1], limits.seconds)) ||
         (words[0] == kPlay && ParseWait(words[1], limits.playing_seconds)) ||
         (words[0] == kCores && absl::SimpleAtoi(words[1], &limits.cores)));
    if (!is_read) {
      return absl::InvalidArgumentError(absl::StrCat(
          "Not a limit for reading: \"", bedrock::EscapeBytes(line), "\""));
    }
  }
  RETURN_IF_ERROR(CheckReadLimits(limits));
  return limits;
}

}  // namespace refold
