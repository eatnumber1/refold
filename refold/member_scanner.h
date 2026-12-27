// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes the output of a block apart into its members: checks each against its
// CRC-32, hashes it, recognises its type, and keeps those that are archives.
#ifndef REFOLD_MEMBER_SCANNER_H_
#define REFOLD_MEMBER_SCANNER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/content_type.h"
#include "refold/hash.h"
#include "refold/sdk.h"

namespace refold {

struct MemberReport {
  uint64_t size = 0;
  // The archive's, which the member matched.
  std::optional<uint32_t> crc32;
  std::string blake3;
  ContentType type;
  // A copy of a member that is a 7z archive, or why there is none.
  std::optional<absl::StatusOr<bedrock::FileDescriptor>> archive;
};

// Where the copies go: files without a name in `directory`, of at most
// `limit` bytes together for one block.
struct Spool {
  std::string directory;
  uint64_t limit = 0;
};

class MemberScanner {
 public:
  // `members` and `spool` must outlive the scanner.
  MemberScanner(std::span<const Member> members, const Spool &spool)
      : members_(members), spool_(spool), spool_left_(spool.limit) {}

  // The next bytes of the block. kDataLoss if a member does not match.
  absl::Status Update(std::span<const uint8_t> data);

  // Of the members that are complete.
  std::vector<MemberReport> TakeReports() { return std::move(reports_); }

 private:
  void Copy(std::span<const uint8_t> data);
  absl::Status Complete();

  std::span<const Member> members_;
  const Spool &spool_;
  uint64_t spool_left_;
  std::vector<MemberReport> reports_;
  // Of the member that is not complete.
  uint64_t done_ = 0;
  Crc32 crc32_;
  Blake3 blake3_;
  std::vector<uint8_t> front_;
  std::optional<absl::StatusOr<bedrock::FileDescriptor>> copy_;
};

}  // namespace refold

#endif  // REFOLD_MEMBER_SCANNER_H_
