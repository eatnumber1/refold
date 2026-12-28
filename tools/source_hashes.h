// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The hashes of source_hashes.bzl.
#ifndef TOOLS_SOURCE_HASHES_H_
#define TOOLS_SOURCE_HASHES_H_

#include <map>
#include <set>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace refold {

struct SourceHash {
  std::string hash;
  // The libraries that it depends on and that have a hash too.
  std::set<std::string> deps = {};

  bool operator==(const SourceHash &) const = default;
};

// By library.
using SourceHashes = std::map<std::string, SourceHash>;

// The hash of each library that `lines` names. A line is "library NAME", or of
// the library before it "dep NAME", "word JSON" or "file PATH", whose contents
// `read` gives.
absl::StatusOr<SourceHashes> HashSources(
    std::string_view lines,
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &path)>
        read);

// A line for each library, "HASH NAME DEP...", and what reads them. A line that
// begins with # says nothing.
std::string FormatHashes(const SourceHashes &hashes);
absl::StatusOr<SourceHashes> ParseHashes(std::string_view text);

// What is wrong with `frozen`, a line for each library: one that has another
// hash in `now`, or none, and one of `now` that is not frozen. It has the line
// of `now` that `frozen` lacks. Nothing is wrong if nothing is frozen.
std::string ChangedSources(const SourceHashes &frozen, const SourceHashes &now);

}  // namespace refold

#endif  // TOOLS_SOURCE_HASHES_H_
