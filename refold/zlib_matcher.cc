// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/zlib_matcher.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/byte_source.h"
#include "zlib.h"

namespace refold {
namespace {

constexpr size_t kPiece = size_t{16} * 1024;

}  // namespace

class ZlibMatcher::Candidate {
 public:
  explicit Candidate(ZlibSettings settings) : settings_(settings) {}
  ~Candidate() { deflateEnd(&stream_); }
  Candidate(const Candidate &) = delete;
  Candidate &operator=(const Candidate &) = delete;

  absl::Status Init() {
    if (deflateInit2(&stream_, settings_.level, Z_DEFLATED, -MAX_WBITS,
                     settings_.memory, Z_DEFAULT_STRATEGY) != Z_OK) {
      return absl::ResourceExhaustedError("No memory for zlib");
    }
    return absl::OkStatus();
  }

  ZlibSettings settings() const { return settings_; }
  // How many bytes it has made, all of them right.
  uint64_t made = 0;
  bool failed = false;
  z_stream &stream() { return stream_; }

 private:
  ZlibSettings settings_;
  z_stream stream_{};
};

ZlibMatcher::ZlibMatcher(std::unique_ptr<ByteSource> packed, uint64_t limit)
    : packed_(std::move(packed)), out_(kPiece), left_(limit) {}
ZlibMatcher::~ZlibMatcher() = default;

absl::StatusOr<std::unique_ptr<ZlibMatcher>> ZlibMatcher::Create(
    std::unique_ptr<ByteSource> packed, uint64_t limit) {
  std::unique_ptr<ZlibMatcher> matcher(
      new ZlibMatcher(std::move(packed), limit));
  for (int memory : {8, 9}) {
    for (int level = Z_BEST_SPEED; level <= Z_BEST_COMPRESSION; ++level) {
      matcher->candidates_.push_back(std::make_unique<Candidate>(
          ZlibSettings{.level = level, .memory = memory}));
      RETURN_IF_ERROR(matcher->candidates_.back()->Init());
    }
  }
  return matcher;
}

absl::Status ZlibMatcher::Update(std::span<const uint8_t> data) {
  // In pieces, so that no candidate gets far ahead of another.
  while (!data.empty() && !candidates_.empty()) {
    if (left_ == 0) {
      match_.is_complete = false;
      for (const std::unique_ptr<Candidate> &candidate : candidates_) {
        match_.settings.push_back(candidate->settings());
      }
      Stop();
      break;
    }
    std::span<const uint8_t> piece = data.first(static_cast<size_t>(
        std::min({uint64_t{data.size()}, uint64_t{kPiece}, left_})));
    RETURN_IF_ERROR(Compress(piece, false));
    data = data.subspan(piece.size());
    left_ -= piece.size();
  }
  return absl::OkStatus();
}

absl::StatusOr<ZlibMatch> ZlibMatcher::Finish() {
  RETURN_IF_ERROR(Compress({}, true));
  if (!candidates_.empty()) {
    // The stream may go on after what they made.
    uint64_t end = kept_begin_ + kept_.size();
    ASSIGN_OR_RETURN(size_t more, packed_->Read(out_));
    end += more;
    for (const std::unique_ptr<Candidate> &candidate : candidates_) {
      if (candidate->made == end) {
        match_.settings.push_back(candidate->settings());
      }
    }
  }
  return match_;
}

void ZlibMatcher::Stop() {
  candidates_.clear();
  // Nothing waits for this reader any more.
  packed_.reset();
  kept_.clear();
}

absl::Status ZlibMatcher::Compress(std::span<const uint8_t> data, bool finish) {
  for (const std::unique_ptr<Candidate> &candidate : candidates_) {
    z_stream &stream = candidate->stream();
    // zlib does not write to its input, but does not say so in the type.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): see above.
    stream.next_in = const_cast<Bytef *>(data.data());
    stream.avail_in = static_cast<uInt>(data.size());
    int result = Z_OK;
    do {
      stream.next_out = out_.data();
      stream.avail_out = static_cast<uInt>(out_.size());
      // Z_BUF_ERROR says that there was nothing to do.
      result = deflate(&stream, finish ? Z_FINISH : Z_NO_FLUSH);
      std::span<const uint8_t> made =
          std::span(out_).first(out_.size() - stream.avail_out);
      ASSIGN_OR_RETURN(bool matches, Matches(candidate->made, made));
      if (!matches) {
        candidate->failed = true;
        break;
      }
      candidate->made += made.size();
      match_.longest_prefix = std::max(match_.longest_prefix, candidate->made);
    } while (stream.avail_out == 0 || (finish && result == Z_OK));
  }
  std::erase_if(candidates_,
                [](const auto &candidate) { return candidate->failed; });
  if (candidates_.empty()) {
    Stop();
    return absl::OkStatus();
  }
  uint64_t slowest =
      (*absl::c_min_element(candidates_, [](const auto &a, const auto &b) {
        return a->made < b->made;
      }))->made;
  auto end = kept_.begin() + static_cast<ptrdiff_t>(slowest - kept_begin_);
  kept_.erase(kept_.begin(), end);
  kept_begin_ = slowest;
  return absl::OkStatus();
}

absl::StatusOr<bool> ZlibMatcher::Matches(uint64_t position,
                                          std::span<const uint8_t> made) {
  while (kept_begin_ + kept_.size() < position + made.size()) {
    std::vector<uint8_t> more(static_cast<size_t>(position + made.size() -
                                                  kept_begin_ - kept_.size()));
    ASSIGN_OR_RETURN(size_t count, packed_->Read(more));
    if (count == 0) break;
    kept_.insert(kept_.end(), more.begin(),
                 more.begin() + static_cast<ptrdiff_t>(count));
  }
  auto from = kept_.begin() + static_cast<ptrdiff_t>(position - kept_begin_);
  auto [made_end, kept_end] =
      std::mismatch(made.begin(), made.end(), from, kept_.end());
  uint64_t same = static_cast<uint64_t>(made_end - made.begin());
  match_.longest_prefix = std::max(match_.longest_prefix, position + same);
  return made_end == made.end();
}

}  // namespace refold
