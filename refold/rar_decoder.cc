// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/rar_decoder.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "refold/byte_source.h"
#include "refold/core/encoding.h"
#include "refold/rar_bits.h"
#include "refold/window_reads.h"

namespace refold {
namespace {

// How much is unpacked before some is handed out.
constexpr uint64_t kStep = uint64_t{64} << 10;
// No copy is as long.
constexpr uint64_t kLongestCopy = uint64_t{64} << 10;

// How a checkpoint says whether more is read of the file.
constexpr uint64_t kGoesOn = 0;
constexpr uint64_t kEnded = 1;
constexpr uint64_t kFailed = 2;

// What is wrong with the file itself, damage or a filter that is not known,
// stays so. After any other fault, as of a disk, another decoder may get
// further.
bool IsOfFile(const absl::Status &status) {
  return status.ok() || absl::IsDataLoss(status) ||
         absl::IsUnimplemented(status);
}

}  // namespace

RarDecoder::RarDecoder(uint64_t window, uint64_t most_waiting)
    : window_(window) {
  auto size = static_cast<size_t>(window + most_waiting + kStep + kLongestCopy);
  ring_memory_.reset(static_cast<uint8_t *>(std::calloc(size, 1)));
  if (ring_memory_ != nullptr) {
    ring_ = bedrock::SpanOf(ring_memory_.get(), size);
  }
}

absl::Status RarDecoder::HasMemory() const {
  if (!ring_.empty()) return absl::OkStatus();
  return absl::ResourceExhaustedError(
      absl::StrCat("No memory for a dictionary of ", window_, " bytes"));
}

RarDecoder::~RarDecoder() = default;

void RarDecoder::Begin(ByteSource &packed, uint64_t size, bool solid) {
  absl::Status solid_status = BeginFile();
  input_ = std::make_unique<RarInput>(packed);
  if (!solid) {
    solid_begin_ = unpacked_;
    status_ = absl::OkStatus();
    Forget();
  } else {
    status_.Update(rest_);
    if (IsOfFile(status_) && (!status_.ok() || !solid_status.ok())) {
      status_ = absl::DataLossError(
          "It needs a file before it that could not be unpacked");
    }
  }
  rest_ = absl::OkStatus();
  DropFilters();
  file_begin_ = unpacked_;
  taken_ = unpacked_;
  size_ = size;
  read_ = 0;
  ended_ = false;
  failed_ = absl::OkStatus();
  ready_ = {};
}

absl::StatusOr<size_t> RarDecoder::Read(std::span<uint8_t> out) {
  RETURN_IF_ERROR(HasMemory());
  RETURN_IF_ERROR(status_);
  if (out.empty()) return 0;
  if (read_ == size_) {
    // What is left can be of use to a solid file. Without it this one is whole.
    ready_ = {};
    while (true) {
      absl::StatusOr<std::span<const uint8_t>> rest = Next();
      if (rest.ok() && !rest->empty()) continue;
      if (!IsOfFile(rest.status())) rest_ = rest.status();
      break;
    }
    ended_ = true;
    failed_ = absl::OkStatus();
    // It may have stopped at damage.
    DropFilters();
    taken_ = unpacked_;
    return 0;
  }
  if (ready_.empty()) {
    absl::StatusOr<std::span<const uint8_t>> next = Next();
    if (next.ok() && next->empty()) {
      next = absl::DataLossError("A file is shorter than its header says");
    }
    if (!next.ok()) {
      status_ = next.status();
      return status_;
    }
    ready_ = *next;
  }
  size_t count = static_cast<size_t>(
      std::min<uint64_t>(std::min(out.size(), ready_.size()), size_ - read_));
  std::ranges::copy(ready_.first(count), out.begin());
  ready_ = ready_.subspan(count);
  read_ += count;
  return count;
}

absl::StatusOr<std::span<const uint8_t>> RarDecoder::Next() {
  while (true) {
    uint64_t end = unpacked_;
    if (std::optional<ByteRange> filter = FirstFilter()) {
      if (filter->begin == taken_) {
        if (unpacked_ >= filter->end) {
          RETURN_IF_ERROR(Filter(*filter));
          if (!filtered_.empty()) return filtered_;
          continue;
        }
        if (ended_) {
          return absl::DataLossError("A file ends within a filter's bytes");
        }
        RETURN_IF_ERROR(failed_);
        failed_ = Unpack(filter->end);
        continue;
      }
      end = std::min(end, filter->begin);
    }
    if (taken_ < end) {
      auto begin = static_cast<size_t>(taken_ % ring_.size());
      size_t count = static_cast<size_t>(
          std::min<uint64_t>(end - taken_, ring_.size() - begin));
      taken_ += count;
      return std::span<const uint8_t>(ring_).subspan(begin, count);
    }
    if (ended_) return std::span<const uint8_t>();
    RETURN_IF_ERROR(failed_);
    failed_ = Unpack(unpacked_ + kStep);
  }
}

absl::Status RarDecoder::Filter(const ByteRange &range) {
  filtered_.resize(static_cast<size_t>(range.end - range.begin));
  auto from = static_cast<size_t>(range.begin % ring_.size());
  size_t front = std::min(filtered_.size(), ring_.size() - from);
  std::ranges::copy(std::span(ring_).subspan(from, front), filtered_.begin());
  std::ranges::copy(std::span(ring_).first(filtered_.size() - front),
                    std::span(filtered_).subspan(front).begin());
  taken_ = range.end;
  RETURN_IF_ERROR(
      RunFilters(static_cast<uint32_t>(range.begin - file_begin_), filtered_));
  std::optional<ByteRange> next = FirstFilter();
  if (next.has_value() && next->begin < taken_) return NotPackedByRar();
  return absl::OkStatus();
}

void RarDecoder::Copy(uint64_t distance, uint64_t length) {
  if (reads_.has_value()) Note(*reads_, distance, length);
  // RAR's own takes zeros for what is before the first file. So does this for
  // a distance that no copy had yet, as a checkpoint has no byte for it.
  for (; length > 0 && distance > unpacked_ - solid_begin_; --length) Put(0);
  if (distance > window_ || distance == 0) {
    for (; length > 0; --length) Put(0);
    return;
  }
  auto from = static_cast<size_t>((unpacked_ - distance) % ring_.size());
  for (; length > 0; --length) {
    Put(ring_[from]);
    if (++from == ring_.size()) from = 0;
  }
}

void RarDecoder::Note(WindowReads &reads, uint64_t distance, uint64_t length) {
  uint64_t position = unpacked_;
  // The rest is made of these again.
  uint64_t end = position + std::min(distance, length);
  // Zeros are for what is not there.
  position = std::max(position, solid_begin_ + distance);
  if (distance > window_) return;
  while (position < end) {
    auto begin = static_cast<size_t>((position - distance) % ring_.size());
    size_t count = static_cast<size_t>(
        std::min<uint64_t>(end - position, ring_.size() - begin));
    reads.OnRead(position, distance,
                 std::span<const uint8_t>(ring_).subspan(begin, count));
    position += count;
  }
}

absl::Status RarDecoder::Save(std::string &state) {
  RETURN_IF_ERROR(status_);
  RETURN_IF_ERROR(rest_);
  if (!IsOfFile(failed_)) return failed_;
  if (!reads_.has_value()) {
    ASSIGN_OR_RETURN(reads_, WindowReads::Create(window_));
  }
  reads_->Begin(unpacked_);
  uint64_t stopped = ended_ ? kEnded : failed_.ok() ? kGoesOn : kFailed;
  for (uint64_t number :
       {solid_begin_, file_begin_, unpacked_, taken_, size_, read_, stopped}) {
    AppendShortNumber(state, number);
  }
  RETURN_IF_ERROR(SaveState(state));
  AppendText(state, std::string(ready_.begin(), ready_.end()));
  // What waits for a filter.
  for (uint64_t i = taken_; i < unpacked_; ++i) {
    state.push_back(static_cast<char>(ring_[i % ring_.size()]));
  }
  return absl::OkStatus();
}

absl::Status RarDecoder::SaveNeeded(std::string &needed) {
  RETURN_IF_ERROR(status_);
  if (reads_.has_value()) reads_->Save(needed);
  SaveStateNeeded(needed);
  return absl::OkStatus();
}

absl::Status RarDecoder::Restore(ByteSource &packed, Decoder &state,
                                 Decoder &needed) {
  RETURN_IF_ERROR(HasMemory());
  for (uint64_t *absl_nonnull number :
       {&solid_begin_, &file_begin_, &unpacked_, &taken_, &size_, &read_}) {
    *number = state.ShortNumber();
  }
  uint64_t stopped = state.ShortNumber();
  ended_ = stopped == kEnded;
  if (stopped == kFailed) failed_ = NotPackedByRar();
  // More than any disk has, and far from where numbers begin again at 0.
  constexpr uint64_t kMostUnpacked = uint64_t{1} << 62;
  if (!state.ok || stopped > kFailed || solid_begin_ > unpacked_ ||
      file_begin_ > taken_ || taken_ > unpacked_ || unpacked_ > kMostUnpacked ||
      unpacked_ - taken_ > ring_.size() - window_ || read_ > size_) {
    return NotPackedByRar();
  }
  end_ = static_cast<size_t>(unpacked_ % ring_.size());
  input_ = std::make_unique<RarInput>(packed);
  RETURN_IF_ERROR(RestoreWindow(needed, unpacked_, window_, ring_));
  RETURN_IF_ERROR(RestoreState(state, needed));
  std::string_view ready = state.Text();
  filtered_.assign(ready.begin(), ready.end());
  ready_ = filtered_;
  std::string_view waiting = state.Bytes(unpacked_ - taken_);
  if (!state.ok) return NotPackedByRar();
  for (size_t i = 0; i < waiting.size(); ++i) {
    ring_[(taken_ + i) % ring_.size()] = static_cast<uint8_t>(waiting[i]);
  }
  return absl::OkStatus();
}

}  // namespace refold
