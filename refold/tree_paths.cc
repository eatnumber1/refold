// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/tree_paths.h"

#include <fcntl.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace refold {

void TreePaths::Add(size_t parent, std::string name) {
  places_.push_back({.parent = parent, .name = std::move(name)});
}

std::vector<const TreePaths::Place *> TreePaths::PlacesTo(size_t node) const {
  std::vector<const Place *> places;
  for (; node != 0; node = places_[node].parent) {
    places.push_back(&places_[node]);
  }
  return places;
}

std::string TreePaths::PathOf(size_t node) const {
  std::string path = ".";
  std::vector<const Place *> places = PlacesTo(node);
  for (; !places.empty(); places.pop_back()) {
    absl::StrAppend(&path, "/", places.back()->name);
  }
  return path;
}

absl::StatusOr<bedrock::FileDescriptor> TreePaths::Open(
    const bedrock::FileDescriptor &root, size_t node) const {
  constexpr int kFlags = O_PATH | O_NOFOLLOW | O_CLOEXEC;
  ASSIGN_OR_RETURN(bedrock::FileDescriptor file,
                   bedrock::syscalls::openat(root, ".", kFlags));
  std::vector<const Place *> places = PlacesTo(node);
  for (; !places.empty(); places.pop_back()) {
    ASSIGN_OR_RETURN(
        file, bedrock::syscalls::openat(file, places.back()->name, kFlags));
  }
  return file;
}

}  // namespace refold
