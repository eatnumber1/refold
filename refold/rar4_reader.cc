// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar4_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/termination_signals.h"
#include "refold/clocks.h"
#include "refold/hash.h"
#include "refold/rar_archive.h"
#include "refold/stream_reader.h"

namespace refold {

Rar4Reader::Rar4Reader(
    std::span<const bedrock::FileDescriptor *absl_nonnull const> volumes,
    const RarArchive &archive, const bedrock::TerminationFlag &stop)
    : archive_(archive), stop_(stop), scratch_(size_t{1} << 18) {
  for (const bedrock::FileDescriptor *file : volumes) {
    volumes_.push_back({.file = file, .hash = {}});
  }
}

absl::StatusOr<size_t> Rar4Reader::ReadVolume(Volume &volume,
                                              std::span<uint8_t> out) {
  if (stop_.IsSet()) return absl::CancelledError("Stopped by a signal");
  absl::StatusOr<size_t> count = bedrock::syscalls::pread(
      *volume.file, out.data(), out.size(), static_cast<off_t>(volume.offset));
  if (!count.ok()) {
    can_go_on_ = false;
    return count.status();
  }
  volume.offset += *count;
  ASSIGN_OR_RETURN(Clocks begin, ReadClocks());
  volume.hash.Update(out.first(*count));
  ASSIGN_OR_RETURN(Clocks end, ReadClocks());
  hash_clocks_ += end - begin;
  return *count;
}

absl::Status Rar4Reader::ReadTo(Volume &volume, uint64_t offset) {
  while (volume.offset < offset) {
    size_t size = static_cast<size_t>(
        std::min<uint64_t>(offset - volume.offset, scratch_.size()));
    ASSIGN_OR_RETURN(size_t count,
                     ReadVolume(volume, std::span(scratch_).first(size)));
    if (count == 0) return absl::DataLossError("A volume became shorter");
  }
  return absl::OkStatus();
}

absl::StatusOr<size_t> Rar4Reader::Packed::Read(std::span<uint8_t> out) {
  while (!parts_.empty() && done_ == parts_.front().size) {
    parts_ = parts_.subspan(1);
    done_ = 0;
  }
  if (parts_.empty() || out.empty()) return 0;
  const RarMember::Part &part = parts_.front();
  Volume &volume = reader_.volumes_[part.volume];
  RETURN_IF_ERROR(reader_.ReadTo(volume, part.offset + done_));
  size_t size =
      static_cast<size_t>(std::min<uint64_t>(out.size(), part.size - done_));
  ASSIGN_OR_RETURN(size_t count, reader_.ReadVolume(volume, out.first(size)));
  if (count == 0) return absl::DataLossError("A volume became shorter");
  done_ += count;
  return count;
}

absl::StatusOr<std::optional<StreamEntry>> Rar4Reader::Next() {
  bool is_needed = member_ != nullptr && member_->method != 0 &&
                   next_ < archive_.members.size() &&
                   (archive_.solid || archive_.members[next_].solid);
  // A solid member needs all of the one before it, even if nobody else does.
  while (is_needed && !ended_) {
    absl::StatusOr<size_t> count = Read(scratch_);
    if (count.ok()) continue;
    if (absl::IsCancelled(count.status()) || !can_go_on_) return count.status();
    solid_status_ = absl::DataLossError(
        "It needs a member before it that could not be unpacked");
    break;
  }
  if (next_ == archive_.members.size()) return std::nullopt;
  member_ = &archive_.members[next_++];
  packed_.emplace(*this, member_->parts);
  began_ = false;
  // One without contents changes nothing.
  ended_ = member_->unpacked_size == 0;
  return StreamEntry{
      .name = member_->name,
      .size = member_->unpacked_size,
      .directory = member_->directory,
      .link = member_->link,
      .regular =
          !member_->link && (!member_->directory || member_->unpacked_size > 0),
      .encrypted = member_->encrypted,
  };
}

absl::StatusOr<size_t> Rar4Reader::Read(std::span<uint8_t> out) {
  constexpr int kVersion = 29;
  if (member_ == nullptr || !packed_.has_value() || ended_) return 0;
  if (member_->encrypted) return absl::UnimplementedError("Encrypted");
  if (member_->split_before) {
    return absl::DataLossError("A member has no beginning");
  }
  if (member_->method == 0) return packed_->Read(out);
  if (member_->version < kVersion) {
    return absl::UnimplementedError("A method of RAR 2 or before");
  }
  if (!began_) {
    if (!member_->solid) solid_status_ = absl::OkStatus();
    RETURN_IF_ERROR(solid_status_);
    decoder_.Begin(*packed_, member_->unpacked_size, member_->solid);
    began_ = true;
  }
  absl::StatusOr<size_t> count = decoder_.Read(out);
  if (count.ok() && *count == 0 && !out.empty()) ended_ = true;
  return count;
}

absl::StatusOr<std::vector<std::string>> Rar4Reader::HashVolumes() {
  std::vector<std::string> hashes;
  for (Volume &volume : volumes_) {
    while (true) {
      ASSIGN_OR_RETURN(size_t count, ReadVolume(volume, scratch_));
      if (count == 0) break;
    }
    hashes.push_back(volume.hash.Hex());
  }
  return hashes;
}

}  // namespace refold
