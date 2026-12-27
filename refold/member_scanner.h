// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Takes the output of a block apart into its members: checks each against its
// CRC-32, hashes it, recognises its type, and keeps those that are archives.
#ifndef REFOLD_MEMBER_SCANNER_H_
#define REFOLD_MEMBER_SCANNER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/cd_image_scanner.h"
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
  // A copy of a member that is an archive that SurveyArchive knows, but not of
  // a compressed file that is no tar archive, or why
  // there is none.
  std::optional<absl::StatusOr<bedrock::FileDescriptor>> archive;
  // Member's.
  uint64_t volume_set = 0;
  // Of a member that MayBeRawCdImage.
  std::optional<absl::StatusOr<CdImageCounts>> cd_image;
  // Whether it is not one of those, but is named like one and as long as whole
  // sectors with their subchannel data.
  bool may_have_subchannels = false;
};

// Members of one type whose sizes have the same number of bits.
struct MemberCount {
  ContentType type;
  int size_bits = 0;
  uint64_t members = 0;
  uint64_t bytes = 0;
};

// Where the copies go: files without a name in `directory`, of at most
// `limit` bytes together for one block.
struct Spool {
  std::string directory;
  uint64_t limit = 0;
};

// How many more members are reported one by one, and how many more archives and
// CD images are looked into, whose reports come on top. All else is only
// counted: the reports of a block and of all the archives inside it are in
// memory together, and a hostile archive could hold millions.
struct MemberAllowance {
  size_t listed = 100'000;
  size_t opened = 20'000;
  // Blocks of the archives inside that are measured.
  size_t blocks = 20'000;
  // What those may unpack to: a small file can hold days of work.
  uint64_t bytes = uint64_t{256} << 30;
};

class MemberScanner {
 public:
  // All of them must outlive the scanner, which takes from the allowance.
  MemberScanner(std::span<const Member> members, const Spool &spool,
                MemberAllowance &allowance)
      : members_(members),
        spool_(spool),
        allowance_(allowance),
        spool_left_(spool.limit) {}

  // Goes on with the output of another block, which may be copied up to the
  // spool's limit less `held` bytes. What was not complete is left out.
  void Begin(std::span<const Member> members, uint64_t held);

  // The next bytes of the block. kDataLoss if a member does not match.
  absl::Status Update(std::span<const uint8_t> data);

  // The bytes of the complete members that have a CRC-32.
  uint64_t checked_bytes() const { return checked_bytes_; }
  // The archives and CD images that the allowance was too small for.
  uint64_t unopened() const { return unopened_; }
  std::vector<MemberCount> TakeMoreMembers();
  // Of the members that are complete.
  std::vector<MemberReport> TakeReports() {
    return std::exchange(reports_, {});
  }

 private:
  // Whether one more may be looked into.
  bool MayOpen();
  void Copy(std::span<const uint8_t> data);
  // Copies these parts, which are all that has been seen of the member.
  void BeginCopy(std::initializer_list<std::span<const uint8_t>> front);
  void ScanCdImage(std::span<const uint8_t> data);
  absl::Status Complete();
  // Forgets the member that is not complete.
  void Reset();

  std::span<const Member> members_;
  const Spool &spool_;
  MemberAllowance &allowance_;
  uint64_t spool_left_;
  std::vector<MemberReport> reports_;
  // By the type's name and the size's bits.
  absl::btree_map<std::pair<std::string_view, int>, MemberCount> more_;
  uint64_t checked_bytes_ = 0;
  uint64_t unopened_ = 0;
  // Of the member that is not complete.
  uint64_t done_ = 0;
  Crc32 crc32_;
  Blake3 blake3_;
  std::vector<uint8_t> front_;
  std::optional<absl::StatusOr<bedrock::FileDescriptor>> copy_;
  // What has been seen of a compressed file, made by program_, until it is
  // enough to know whether it holds a tar archive.
  std::vector<uint8_t> compressed_front_;
  std::string_view program_;
  // Set, null if it is none, once the member is known to be one or not.
  std::optional<std::unique_ptr<CdImageScanner>> cd_scanner_;
  absl::Status cd_status_;
};

}  // namespace refold

#endif  // REFOLD_MEMBER_SCANNER_H_
