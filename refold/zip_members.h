// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Finds the members of a zip archive, of a damaged one too.
#ifndef REFOLD_ZIP_MEMBERS_H_
#define REFOLD_ZIP_MEMBERS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"

namespace refold {

struct FoundZipMember {
  // As the header in front of it has it, with its directories.
  std::string name;
  // zip's own number: 0 is stored, and 8 is Deflate.
  uint16_t method = 0;
  bool is_encrypted = false;
  // Where its packed bytes begin in the file, and how many there are at most.
  // Those of a member whose size is not known run to the next header.
  uint64_t offset = 0;
  uint64_t size = 0;
};

struct FoundZipMembers {
  // In the order in which they lie in the file. None overlaps another.
  std::vector<FoundZipMember> members;
  // Whether the archive's directory could be read. Without it the members are
  // those whose headers were found.
  bool has_directory = false;
};

// kInvalidArgument for what is no zip archive: it has no directory, and does
// not begin with a member.
absl::StatusOr<FoundZipMembers> FindZipMembers(const Bytes &file);

}  // namespace refold

#endif  // REFOLD_ZIP_MEMBERS_H_
