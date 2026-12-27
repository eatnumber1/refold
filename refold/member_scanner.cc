// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_scanner.h"

#include <fcntl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/archive_7z.h"
#include "refold/content_type.h"
#include "refold/hash.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The length of the signature that a 7z archive begins with.
constexpr size_t kSignature = 6;

absl::Status WriteAll(const bedrock::FileDescriptor &file,
                      std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::write(file, data.data(), data.size()));
    data = data.subspan(count);
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status MemberScanner::Update(std::span<const uint8_t> data) {
  while (!data.empty() && !members_.empty()) {
    const Member &member = members_.front();
    size_t count = static_cast<size_t>(
        std::min<uint64_t>(data.size(), member.size - done_));
    std::span<const uint8_t> part = data.first(count);
    data = data.subspan(count);
    crc32_.Update(part);
    blake3_.Update(part);
    std::span<const uint8_t> front =
        part.first(std::min(count, kContentTypeBytes - front_.size()));
    front_.insert(front_.end(), front.begin(), front.end());
    Copy(part);
    done_ += count;
    if (done_ == member.size) RETURN_IF_ERROR(Complete());
  }
  return absl::OkStatus();
}

void MemberScanner::Copy(std::span<const uint8_t> data) {
  if (!copy_.has_value()) {
    // The first call with the whole signature decides. All that came before
    // it is in front_, and so is a part of `data`.
    if (done_ >= kSignature || front_.size() < kSignature ||
        ContentTypeOf(std::span(front_).first(kSignature)).name != "7z") {
      return;
    }
    uint64_t size = members_.front().size;
    if (size > spool_left_) {
      copy_ = absl::OutOfRangeError("The archive is too large to copy");
      return;
    }
    spool_left_ -= size;
    copy_ = bedrock::syscalls::openat(bedrock::DirFd::kCwd, spool_.directory,
                                      O_TMPFILE | O_RDWR, 0600);
    if (!copy_->ok()) return;
    if (absl::Status status = WriteAll(**copy_, std::span(front_).first(done_));
        !status.ok()) {
      copy_ = status;
    }
  }
  if (!copy_->ok()) return;
  if (absl::Status status = WriteAll(**copy_, data); !status.ok()) {
    copy_ = status;
  }
}

absl::Status MemberScanner::Complete() {
  const Member &member = members_.front();
  if (member.crc32.has_value() && crc32_.value() != *member.crc32) {
    return absl::DataLossError("Wrong CRC-32 of a file in the block");
  }
  reports_.push_back({.size = member.size,
                      .crc32 = member.crc32,
                      .blake3 = blake3_.Hex(),
                      .type = ContentTypeOf(front_),
                      .archive = std::move(copy_)});
  members_ = members_.subspan(1);
  done_ = 0;
  crc32_ = Crc32();
  blake3_ = Blake3();
  front_.clear();
  copy_.reset();
  return absl::OkStatus();
}

}  // namespace refold
