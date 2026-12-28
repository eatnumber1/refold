// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/source_hashes.h"

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/hash.h"

namespace refold {
namespace {

// With its size, so that no two lists of texts are the same.
void Add(Blake3 &hash, std::string_view text) {
  hash.Update(bedrock::BlobOf(absl::StrCat(text.size(), " ")));
  hash.Update(bedrock::BlobOf(text));
}

std::string FormatLine(const std::string &library, const SourceHash &hash) {
  std::vector<std::string_view> words = {hash.hash, library};
  words.insert(words.end(), hash.deps.begin(), hash.deps.end());
  return absl::StrCat(absl::StrJoin(words, " "), "\n");
}

}  // namespace

absl::StatusOr<SourceHashes> HashSources(
    std::string_view lines,
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &path)>
        read) {
  SourceHashes hashes;
  std::string library;
  std::set<std::string> deps;
  std::optional<Blake3> hash;
  auto finish = [&]() -> absl::Status {
    if (!hash.has_value()) return absl::OkStatus();
    SourceHash found = {.hash = hash->Hex(), .deps = std::exchange(deps, {})};
    if (hashes.emplace(library, std::move(found)).second) {
      return absl::OkStatus();
    }
    return absl::InvalidArgumentError(
        absl::StrCat("There are two of ", library));
  };
  for (std::string_view line : absl::StrSplit(lines, '\n', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&line, "library ")) {
      RETURN_IF_ERROR(finish());
      library = line;
      hash.emplace();
      continue;
    }
    if (!hash.has_value()) {
      return absl::InvalidArgumentError(
          absl::StrCat("Of which library is ", line, "?"));
    }
    if (absl::ConsumePrefix(&line, "file ")) {
      // Not its path, which has the configuration of the build in it.
      ASSIGN_OR_RETURN(std::string contents, read(std::string(line)));
      Add(*hash, contents);
      continue;
    }
    Add(*hash, line);
    if (absl::ConsumePrefix(&line, "dep ")) {
      deps.emplace(line);
    } else if (!line.starts_with("word ")) {
      return absl::InvalidArgumentError(absl::StrCat("What is ", line, "?"));
    }
  }
  RETURN_IF_ERROR(finish());
  for (auto &[name, found] : hashes) {
    std::erase_if(found.deps, [&hashes](const std::string &dep) {
      return !hashes.contains(dep);
    });
  }
  return hashes;
}

std::string FormatHashes(const SourceHashes &hashes) {
  std::string text;
  for (const auto &[library, hash] : hashes) {
    absl::StrAppend(&text, FormatLine(library, hash));
  }
  return text;
}

absl::StatusOr<SourceHashes> ParseHashes(std::string_view text) {
  SourceHashes hashes;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    std::vector<std::string> words = absl::StrSplit(line, ' ');
    if (words.size() < 2 || words[0].size() != Blake3().Hex().size() ||
        !hashes
             .emplace(words[1],
                      SourceHash{.hash = words[0],
                                 .deps = {words.begin() + 2, words.end()}})
             .second) {
      return absl::InvalidArgumentError(
          absl::StrCat("Not the hash of one more library: ", line));
    }
  }
  return hashes;
}

std::string ChangedSources(const SourceHashes &frozen,
                           const SourceHashes &now) {
  std::string wrong;
  std::set<std::string> missing;
  for (const auto &[library, hash] : frozen) {
    auto found = now.find(library);
    if (found == now.end()) {
      absl::StrAppend(&wrong, library, " is gone\n");
      continue;
    }
    if (found->second != hash) {
      absl::StrAppend(&wrong, library,
                      " changed: ", FormatLine(library, found->second));
    }
    for (const std::string &dep : found->second.deps) {
      if (!frozen.contains(dep)) missing.insert(dep);
    }
  }
  for (const std::string &library : missing) {
    auto found = now.find(library);
    absl::StrAppend(&wrong, library, " is not frozen, but what needs it is: ",
                    found == now.end() ? "it has no hash\n"
                                       : FormatLine(library, found->second));
  }
  return wrong;
}

}  // namespace refold
