// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/member_scanner.h"

#include <fcntl.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/archive_7z.h"
#include "refold/cd_image_scanner.h"
#include "refold/cd_sector.h"
#include "refold/content_type.h"
#include "refold/hash.h"
#include "refold/sdk.h"
#include "refold/unpacking_source.h"

namespace refold {
namespace {

// Enough of a file's front to know an archive: tar's takes the most.
constexpr size_t kSignature = kTarHeaderBytes;
// More than the longest block of bzip2, which unpacks only whole ones.
constexpr size_t kCompressedFront = size_t{1} << 20;
// Enough of a file's front for MayBeRawCdImage: a sync pattern.
constexpr size_t kCdFront = 12;
constexpr uint64_t kSectorWithSubchannels = 2448;

// Whether SurveyArchive knows the format.
bool IsSurveyed(const ContentType &type) {
  return type.name == "7z" || type.name == "zip" || type.name == "rar" ||
         type.name == "tar";
}

bool IsNamedLikeAnImage(std::string_view name) {
  return absl::EndsWithIgnoreCase(name, ".bin") ||
         absl::EndsWithIgnoreCase(name, ".img");
}

absl::Status WriteAll(const bedrock::FileDescriptor &file,
                      std::span<const uint8_t> data) {
  while (!data.empty()) {
    ASSIGN_OR_RETURN(size_t count,
                     bedrock::syscalls::write(file, data.data(), data.size()));
    data = data.subspan(count);
  }
  return absl::OkStatus();
}

// The bytes that it is given, which must outlive it.
class SpanSource final : public ByteSource {
 public:
  explicit SpanSource(std::span<const uint8_t> bytes) : left_(bytes) {}

  absl::StatusOr<size_t> Read(std::span<uint8_t> out) override {
    size_t count = std::min(out.size(), left_.size());
    std::ranges::copy(left_.first(count), out.begin());
    left_ = left_.subspan(count);
    return count;
  }

 private:
  std::span<const uint8_t> left_;
};

// Whether the compressed file that begins with `front` holds a tar archive. One
// that is damaged before that is known is taken for any other file: its
// signature may be all that it has of a compressed one.
absl::StatusOr<bool> HoldsTar(std::string_view program,
                              std::span<const uint8_t> front) {
  // It is short.
  bedrock::TerminationFlag never;
  ASSIGN_OR_RETURN(std::unique_ptr<UnpackingSource> source,
                   UnpackingSource::Create(
                       program, std::make_unique<SpanSource>(front), never));
  absl::StatusOr<bool> is_tar = IsTar(*source);
  if (absl::IsDataLoss(is_tar.status())) return false;
  return is_tar;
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
    ScanCdImage(part);
    done_ += count;
    if (done_ == member.size) RETURN_IF_ERROR(Complete());
  }
  return absl::OkStatus();
}

bool MemberScanner::MayOpen() {
  if (allowance_.opened == 0) {
    ++unopened_;
    return false;
  }
  --allowance_.opened;
  return true;
}

void MemberScanner::Copy(std::span<const uint8_t> data) {
  if (copy_.has_value()) {
    if (!copy_->ok()) return;
    if (absl::Status status = WriteAll(**copy_, data); !status.ok()) {
      copy_ = status;
    }
    return;
  }
  uint64_t size = members_.front().size;
  if (!compressed_front_.empty()) {
    compressed_front_.insert(compressed_front_.end(), data.begin(), data.end());
  } else {
    // The first call with the whole signature decides. All that came before it
    // is in front_, and so is a part of `data`.
    size_t needed = static_cast<size_t>(std::min<uint64_t>(size, kSignature));
    if (done_ >= needed || front_.size() < needed) return;
    ContentType type = ContentTypeOf(std::span(front_).first(needed));
    if (IsSurveyed(type)) {
      BeginCopy({std::span(front_).first(done_), data});
      return;
    }
    if (type.kind != "stream") return;
    program_ = type.name;
    compressed_front_.assign(front_.begin(),
                             front_.begin() + static_cast<ptrdiff_t>(done_));
    compressed_front_.insert(compressed_front_.end(), data.begin(), data.end());
  }
  if (compressed_front_.size() < std::min<uint64_t>(size, kCompressedFront)) {
    return;
  }
  // Most compressed files hold no archive, and those are only counted.
  std::vector<uint8_t> front = std::exchange(compressed_front_, {});
  absl::StatusOr<bool> holds_tar = HoldsTar(program_, front);
  if (!holds_tar.ok()) {
    if (MayOpen()) copy_ = holds_tar.status();
  } else if (*holds_tar) {
    BeginCopy({front});
  }
}

void MemberScanner::BeginCopy(
    std::initializer_list<std::span<const uint8_t>> front) {
  if (!MayOpen()) return;
  uint64_t size = members_.front().size;
  if (size > spool_left_) {
    copy_ = absl::OutOfRangeError("The archive is too large to copy");
    return;
  }
  spool_left_ -= size;
  copy_ = bedrock::syscalls::openat(bedrock::DirFd::kCwd, spool_.directory,
                                    O_TMPFILE | O_RDWR, 0600);
  for (std::span<const uint8_t> part : front) {
    if (!copy_->ok()) return;
    if (absl::Status status = WriteAll(**copy_, part); !status.ok()) {
      copy_ = status;
    }
  }
}

void MemberScanner::ScanCdImage(std::span<const uint8_t> data) {
  const Member &member = members_.front();
  if (!cd_scanner_.has_value()) {
    // As in Copy, all that came before `data` is in front_.
    if (front_.size() < std::min<uint64_t>(member.size, kCdFront)) return;
    if (member.size < kCdSectorBytes ||
        !MayBeRawCdImage(front_, member.size, member.name_end) || !MayOpen()) {
      cd_scanner_ = nullptr;
      return;
    }
    cd_scanner_ = std::make_unique<CdImageScanner>();
    cd_status_ = (*cd_scanner_)->Update(std::span(front_).first(done_));
  }
  if (*cd_scanner_ == nullptr || !cd_status_.ok()) return;
  cd_status_ = (*cd_scanner_)->Update(data);
}

std::vector<MemberCount> MemberScanner::TakeMoreMembers() {
  std::vector<MemberCount> counts;
  for (const auto &[key, count] : more_) counts.push_back(count);
  more_.clear();
  return counts;
}

absl::Status MemberScanner::Complete() {
  const Member &member = members_.front();
  if (member.crc32.has_value() && crc32_.value() != *member.crc32) {
    return absl::DataLossError("Wrong CRC-32 of a file in the block");
  }
  if (member.crc32.has_value()) checked_bytes_ += member.size;
  ContentType type = ContentTypeOf(front_);
  std::optional<absl::StatusOr<CdImageCounts>> cd_image;
  if (cd_scanner_.has_value() && *cd_scanner_ != nullptr) {
    cd_image = cd_status_.ok() ? (*cd_scanner_)->Finish()
                               : absl::StatusOr<CdImageCounts>(cd_status_);
  }
  bool may_have_subchannels = !cd_image.has_value() && member.size > 0 &&
                              member.size % kSectorWithSubchannels == 0 &&
                              IsNamedLikeAnImage(member.name_end);
  bool opened = copy_.has_value() || cd_image.has_value();
  if (opened || allowance_.listed > 0) {
    if (!opened) --allowance_.listed;
    reports_.push_back({.size = member.size,
                        .crc32 = member.crc32,
                        .blake3 = blake3_.Hex(),
                        .type = type,
                        .archive = std::move(copy_),
                        .volume_set = member.volume_set,
                        .cd_image = std::move(cd_image),
                        .may_have_subchannels = may_have_subchannels});
  } else {
    int bits = std::bit_width(member.size);
    MemberCount &count = more_[{type.name, bits}];
    count.type = type;
    count.size_bits = bits;
    ++count.members;
    count.bytes += member.size;
  }
  members_ = members_.subspan(1);
  Reset();
  return absl::OkStatus();
}

void MemberScanner::Begin(std::span<const Member> members, uint64_t held) {
  members_ = members;
  spool_left_ = spool_.limit - std::min(spool_.limit, held);
  Reset();
}

void MemberScanner::Reset() {
  done_ = 0;
  crc32_ = Crc32();
  blake3_ = Blake3();
  front_.clear();
  copy_.reset();
  compressed_front_.clear();
  cd_scanner_.reset();
  cd_status_ = absl::OkStatus();
}

}  // namespace refold
