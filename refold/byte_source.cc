// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/byte_source.h"

#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/encoding.h"

namespace refold {

namespace {

absl::Status NoCheckpoints() {
  return absl::UnimplementedError("A decoder has no checkpoints");
}

}  // namespace

ByteSource::~ByteSource() = default;

absl::Status ByteSource::Save(std::string & /*state*/, size_t & /*unread*/) {
  return NoCheckpoints();
}

absl::Status ByteSource::SaveNeeded(std::string & /*needed*/) {
  return NoCheckpoints();
}

absl::Status ByteSource::Restore(Decoder & /*state*/, Decoder & /*needed*/) {
  return NoCheckpoints();
}

absl::Status SaveInput(ByteSource &input, std::span<const uint8_t> unread,
                       std::string &state) {
  size_t left = unread.size();
  RETURN_IF_ERROR(input.Save(state, left));
  std::span<const uint8_t> kept = unread.last(left);
  AppendText(state, std::string(kept.begin(), kept.end()));
  return absl::OkStatus();
}

absl::StatusOr<std::string_view> RestoreInput(ByteSource &input, Decoder &state,
                                              Decoder &needed) {
  RETURN_IF_ERROR(input.Restore(state, needed));
  return state.Text();
}

absl::StatusOr<size_t> ReadUpTo(ByteSource &source, std::span<uint8_t> out) {
  size_t filled = 0;
  while (filled < out.size()) {
    ASSIGN_OR_RETURN(size_t count, source.Read(out.subspan(filled)));
    if (count == 0) break;
    filled += count;
  }
  return filled;
}

absl::StatusOr<size_t> FileSource::Read(std::span<uint8_t> out) {
  size_t want = static_cast<size_t>(std::min<uint64_t>(out.size(), left_));
  if (want == 0) return 0;
  ASSIGN_OR_RETURN(size_t count,
                   bedrock::syscalls::pread(file_, out.data(), want,
                                            static_cast<off_t>(offset_)));
  if (count == 0) {
    return absl::DataLossError(absl::StrCat("The file ends at offset ", offset_,
                                            ", ", left_, " bytes too early"));
  }
  offset_ += count;
  left_ -= count;
  return count;
}

BytesSource::BytesSource(const Bytes &bytes, uint64_t offset, uint64_t size)
    : bytes_(bytes),
      begin_(std::min(offset, bytes.size())),
      offset_(begin_),
      left_(std::min(size, bytes.size() - offset_)) {}

absl::StatusOr<size_t> BytesSource::Read(std::span<uint8_t> out) {
  size_t count = static_cast<size_t>(std::min<uint64_t>(out.size(), left_));
  RETURN_IF_ERROR(bytes_.ReadAt(offset_, out.first(count)));
  offset_ += count;
  left_ -= count;
  return count;
}

absl::Status BytesSource::Save(std::string &state, size_t &unread) {
  AppendNumber(state, offset_ - begin_ - std::exchange(unread, 0));
  return absl::OkStatus();
}

absl::Status BytesSource::SaveNeeded(std::string & /*needed*/) {
  return absl::OkStatus();
}

absl::Status BytesSource::Restore(Decoder &state, Decoder & /*needed*/) {
  uint64_t used = state.Number();
  if (used > left_) {
    return absl::DataLossError("A checkpoint lies behind the packed bytes");
  }
  offset_ += used;
  left_ -= used;
  return absl::OkStatus();
}

}  // namespace refold
