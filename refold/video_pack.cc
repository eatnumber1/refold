// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/video_pack.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/h264_pack.h"
#include "refold/h264_slice.h"

namespace refold {
namespace {

constexpr size_t kMostSet = 4096;
constexpr uint64_t kBlock = uint64_t{4} << 20;
// How much of a file is looked at at once for the start of a unit.
constexpr uint64_t kLook = uint64_t{64} << 10;
// How many streams a file may have. Each is tried for what could be a slice.
constexpr size_t kMostStreams = 16;
// How much before what was asked for is read too, for who goes back.
constexpr uint64_t kBefore = uint64_t{1} << 20;

// The profiles that there are (profile_idc, ITU-T H.264, annex A, G and H).
constexpr std::array<uint8_t, 14> kProfiles = {66, 77, 88, 100, 110, 122, 244,
                                               44, 83, 86, 118, 128, 138, 144};

bool IsSequenceSet(std::span<const uint8_t> unit) {
  return unit.size() >= 5 && (unit[0] & 0x9F) == 7 &&
         absl::c_linear_search(kProfiles, unit[1]) && unit.back() != 0;
}

uint64_t NumberAt(std::span<const uint8_t> bytes, size_t count) {
  uint64_t number = 0;
  for (uint8_t byte : bytes.first(count)) number = number << 8 | byte;
  return number;
}

// A stretch of a file at a time.
class Window {
 public:
  explicit Window(const Bytes &file) : file_(file) {}

  uint64_t size() const { return file_.size(); }
  // As much of the file from `offset` on as there is, up to `size`. It is there
  // until the next call.
  absl::StatusOr<std::span<const uint8_t>> At(uint64_t offset, uint64_t size) {
    size = std::min(size, file_.size() - offset);
    if (offset < begin_ || offset + size > begin_ + bytes_.size()) {
      begin_ = offset - std::min(offset, kBefore);
      bytes_.resize(std::min(offset + std::max(size, kBlock), file_.size()) -
                    begin_);
      RETURN_IF_ERROR(file_.ReadAt(begin_, bytes_));
    }
    return std::span<const uint8_t>(bytes_).subspan(offset - begin_, size);
  }

 private:
  const Bytes &file_;
  uint64_t begin_ = 0;
  std::vector<uint8_t> bytes_;
};

// What a decoder configuration record (ISO/IEC 14496-15, 5.3.3.1) says.
struct Configuration {
  H264Stream stream;
  // How many bytes it is.
  size_t size = 0;
};

// nullopt if `bytes` do not begin with one.
std::optional<Configuration> ReadConfiguration(std::span<const uint8_t> bytes) {
  // Its version, and the sequence set's profile, flags and level, which that
  // has too.
  if (bytes.size() < 12 || bytes[0] != 1 || (bytes[8] & 0x9F) != 7 ||
      !std::ranges::equal(bytes.subspan(1, 3), bytes.subspan(9, 3))) {
    return std::nullopt;
  }
  Configuration configuration;
  size_t count = bytes[5] & 31U;
  if (count == 0) return std::nullopt;
  size_t at = 6;
  for (bool is_sequence : {true, false}) {
    if (!is_sequence) {
      if (at == bytes.size()) return std::nullopt;
      count = bytes[at++];
    }
    for (; count > 0; --count) {
      if (bytes.size() - at < 2) return std::nullopt;
      size_t size = NumberAt(bytes.subspan(at), 2);
      at += 2;
      if (size == 0 || size > bytes.size() - at) return std::nullopt;
      std::span<const uint8_t> set = bytes.subspan(at, size);
      if (is_sequence ? !IsSequenceSet(set) : (set[0] & 0x9F) != 8) {
        return std::nullopt;
      }
      if (!configuration.stream.Show(set)) return std::nullopt;
      at += size;
    }
  }
  configuration.size = at;
  return configuration;
}

// Whether the file is units with start codes. It begins with one, but so does
// an MP4 file whose first box has a certain length. So a sequence set has to
// come soon too.
absl::StatusOr<bool> IsStream(Window &window) {
  ASSIGN_OR_RETURN(std::span<const uint8_t> begin, window.At(0, kBefore));
  size_t zeros = 0;
  while (zeros < begin.size() && begin[zeros] == 0) ++zeros;
  if (zeros < 2 || zeros == begin.size() || begin[zeros] != 1) return false;
  for (size_t i = zeros - 2; i + 8 <= begin.size(); ++i) {
    if (NumberAt(begin.subspan(i), 3) == 1 &&
        IsSequenceSet(begin.subspan(i + 3, 5))) {
      return true;
    }
  }
  return false;
}

// Calls `found` with each configuration, until it returns false.
template <class Found>
absl::Status FindConfigurations(Window &window, Found found) {
  constexpr uint64_t kMost = uint64_t{1} << 16;
  // Where the last one ended.
  uint64_t after = 0;
  for (uint64_t offset = 0; offset < window.size(); offset += kBlock - kMost) {
    ASSIGN_OR_RETURN(std::span<const uint8_t> block, window.At(offset, kBlock));
    bool is_last = offset + block.size() == window.size();
    size_t end = is_last ? block.size() : block.size() - kMost;
    for (size_t i = after > offset ? after - offset : 0; i < end; ++i) {
      if (block[i] != 1) continue;
      std::optional<Configuration> configuration = ReadConfiguration(
          block.subspan(i, std::min<size_t>(block.size() - i, kMost)));
      if (!configuration.has_value()) continue;
      if (!found(configuration->stream)) return absl::OkStatus();
      i += configuration->size - 1;
      after = offset + i + 1;
    }
    if (is_last) break;
  }
  return absl::OkStatus();
}

class Packer {
 public:
  Packer(const Bytes &file, const VideoPackOptions &options,
         H264PackWriter &writer)
      : options_(options), window_(file), writer_(writer) {}

  absl::StatusOr<uint64_t> Pack() {
    ASSIGN_OR_RETURN(bool is_stream, IsStream(window_));
    RETURN_IF_ERROR(is_stream ? PackStream() : PackUnits());
    RETURN_IF_ERROR(RestUpTo(window_.size()));
    return wasted_;
  }

 private:
  // Gives what is not given yet to the rest.
  absl::Status RestUpTo(uint64_t end) {
    while (given_ < end) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> bytes,
                       window_.At(given_, std::min(end - given_, kBlock)));
      RETURN_IF_ERROR(writer_.Rest(bytes));
      given_ += bytes.size();
    }
    return absl::OkStatus();
  }

  // Whether the unit at `offset` was taken as a slice of one of the streams,
  // which is the first of them then.
  absl::StatusOr<bool> Take(uint64_t offset, uint64_t size,
                            size_t length_bytes) {
    for (size_t i = 0; i < streams_.size(); ++i) {
      ASSIGN_OR_RETURN(bool is_taken,
                       TakeOf(streams_[i], offset, size, length_bytes));
      if (!is_taken) continue;
      std::rotate(streams_.begin(),
                  streams_.begin() + static_cast<ptrdiff_t>(i),
                  streams_.begin() + static_cast<ptrdiff_t>(i) + 1);
      last_taken_ = given_ = offset + size;
      return true;
    }
    return false;
  }

  // Whether only what goes on from the last slice is looked at.
  bool LooksOnlyForNext(uint64_t offset) const {
    if (wasted_ <= offset + options_.free_waste) return false;
    // After a slice that was damaged the numbers go on elsewhere. So all are
    // looked at again some way behind the last one, but not for long, as there
    // may be nothing but sound.
    constexpr uint64_t kSoon = uint64_t{64} << 10;
    constexpr uint64_t kLong = uint64_t{8} << 20;
    uint64_t distance = (offset - last_taken_) % (8 * kLong);
    return distance < kSoon || distance > kLong;
  }

  absl::StatusOr<bool> TakeOf(H264Stream &stream, uint64_t offset,
                              uint64_t size, size_t length_bytes) {
    // A file could have what looks like the start of a unit in every place. No
    // more is looked at in vain than is quick beside packing.
    if (wasted_ > options_.most_waste * offset + options_.free_waste) {
      return false;
    }
    // Sound is full of bytes that could begin a unit, and most would be long.
    for (uint64_t looked = H264PackWriter::kMostHeader; looked < size;
         looked *= 8) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> begin,
                       window_.At(offset, looked));
      H264SliceBeginning beginning =
          H264PackWriter::Look(stream, begin, LooksOnlyForNext(offset));
      if (!beginning.may_go_on) {
        // To refuse a header takes about as long as to read so many bytes.
        constexpr size_t kHeader = 8;
        wasted_ += std::max(beginning.read, kHeader);
        return false;
      }
    }
    RETURN_IF_ERROR(RestUpTo(offset - length_bytes));
    ASSIGN_OR_RETURN(std::span<const uint8_t> unit, window_.At(offset, size));
    ASSIGN_OR_RETURN(bool is_taken, writer_.Slice(stream, unit, length_bytes));
    if (!is_taken) wasted_ += size;
    return is_taken;
  }

  // Takes a set among the units.
  void Show(std::span<const uint8_t> unit) {
    // Most only say again what is known.
    if (streams_.front().Has(unit)) return;
    // It may be of another stream than the last slice, so that one is kept too.
    if (last_new_ != last_taken_) {
      streams_.insert(streams_.begin(), H264Stream(streams_.front()));
      last_new_ = last_taken_;
    }
    streams_.front().Show(unit);
    auto same = std::find_if(streams_.begin() + 1, streams_.end(),
                             [&](const H264Stream &stream) {
                               return stream.IsLike(streams_.front());
                             });
    if (same != streams_.end()) {
      std::rotate(streams_.begin(), same, same + 1);
      streams_.erase(streams_.begin() + 1);
      last_new_.reset();
    }
    if (streams_.size() > kMostStreams) streams_.pop_back();
  }

  // With start codes.
  absl::Status PackStream() {
    streams_.resize(1);
    std::optional<uint64_t> begin;
    int zeros = 0;
    for (uint64_t offset = 0; offset < window_.size();) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> read,
                       window_.At(offset, kBlock));
      // Units are looked at while this goes on.
      std::vector<uint8_t> block(read.begin(), read.end());
      for (size_t i = 0; i < block.size(); ++i) {
        if (block[i] == 0) {
          ++zeros;
          continue;
        }
        if (block[i] == 1 && zeros >= 2) {
          uint64_t code = offset + i - static_cast<uint64_t>(zeros);
          if (begin.has_value()) RETURN_IF_ERROR(StreamUnit(*begin, code));
          begin = offset + i + 1;
        }
        zeros = 0;
      }
      offset += block.size();
    }
    if (!begin.has_value()) return absl::OkStatus();
    return StreamUnit(*begin, window_.size() - static_cast<uint64_t>(zeros));
  }

  absl::Status StreamUnit(uint64_t begin, uint64_t end) {
    if (begin >= end || end - begin > options_.most_unit)
      return absl::OkStatus();
    ASSIGN_OR_RETURN(bool is_taken, Take(begin, end - begin, 0));
    if (is_taken || end - begin > kMostSet) return absl::OkStatus();
    ASSIGN_OR_RETURN(std::span<const uint8_t> unit,
                     window_.At(begin, end - begin));
    streams_.front().Show(unit);
    return absl::OkStatus();
  }

  // With their lengths.
  absl::Status PackUnits() {
    RETURN_IF_ERROR(FindConfigurations(window_, [&](const H264Stream &found) {
      if (absl::c_none_of(streams_, [&](const H264Stream &stream) {
            return stream.IsLike(found);
          })) {
        streams_.push_back(found);
      }
      return streams_.size() < kMostStreams;
    }));
    if (streams_.empty()) return absl::OkStatus();
    // Where a unit that was taken, or a set, ended.
    uint64_t last_end = 0;
    for (uint64_t offset = 0; offset < window_.size();) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> block,
                       window_.At(offset, kLook));
      // The first unit that may begin in it, and its length.
      size_t at = 0;
      uint64_t size = 0;
      size_t length_bytes = 0;
      for (size_t i = 4; i < block.size() && size == 0; ++i) {
        uint32_t type = block[i] & 0x9FU;
        if (type != 1 && type != 5 && type != 7 && type != 8) continue;
        // Matroska may leave out a first byte that is always the same.
        length_bytes = block[i - 4] == 0 && offset + i - 4 >= given_ ? 4 : 3;
        uint64_t length = NumberAt(block.subspan(i - 3), 3);
        if (length < 2 || length > window_.size() - offset - i ||
            offset + i - length_bytes < given_) {
          continue;
        }
        at = i;
        size = length;
      }
      if (size == 0) {
        if (offset + block.size() == window_.size()) break;
        offset += block.size() - 4;
        continue;
      }
      uint64_t begin = offset + at;
      uint32_t type = block[at] & 31U;
      // The next is looked for from the place after this one, or after it.
      offset = begin - 3;
      if (type == 1 || type == 5) {
        ASSIGN_OR_RETURN(bool is_taken, Take(begin, size, length_bytes));
        if (is_taken) last_end = offset = begin + size;
      } else if (size <= kMostSet) {
        ASSIGN_OR_RETURN(std::span<const uint8_t> unit,
                         window_.At(begin, size + length_bytes + 1));
        // Other bytes that are taken for a set would hide the right one. So a
        // sequence set has to have a picture set behind it, and a picture set
        // has to follow another unit.
        bool has_next =
            unit.size() == size + length_bytes + 1 && (unit.back() & 0x9F) == 8;
        unit = unit.first(size);
        if (type == 7 ? has_next && IsSequenceSet(unit)
                      : begin - length_bytes == last_end) {
          Show(unit);
          last_end = offset = begin + size;
        }
      }
    }
    return absl::OkStatus();
  }

  const VideoPackOptions options_;
  Window window_;
  H264PackWriter &writer_;
  // The one of the last slice that was taken is first.
  std::vector<H264Stream> streams_;
  // Where that slice ended.
  uint64_t last_taken_ = 0;
  // What `last_taken_` was when the first stream was made for a new set.
  std::optional<uint64_t> last_new_;
  // Up to where `writer_` has got the file.
  uint64_t given_ = 0;
  // How many bytes were read of what was no slice in the end.
  uint64_t wasted_ = 0;
};

}  // namespace

absl::StatusOr<bool> HasH264(const Bytes &file) {
  Window window(file);
  ASSIGN_OR_RETURN(bool is_stream, IsStream(window));
  if (is_stream) return true;
  bool has_any = false;
  RETURN_IF_ERROR(FindConfigurations(window, [&](const H264Stream &) {
    has_any = true;
    return false;
  }));
  return has_any;
}

absl::StatusOr<uint64_t> PackVideo(const Bytes &file,
                                   const VideoPackOptions &options,
                                   H264PackWriter &writer) {
  return Packer(file, options, writer).Pack();
}

}  // namespace refold
