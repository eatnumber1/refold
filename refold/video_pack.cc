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
#include "refold/h265_headers.h"
#include "refold/h265_pack.h"
#include "refold/nal_padding.h"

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

// What a unit is for, as its first bytes say.
enum class UnitKind : uint8_t {
  kOther,
  kSlice,
  kSequenceSet,
  kPictureSet,
};

// What a decoder configuration record says.
template <class Stream>
struct Configuration {
  Stream stream;
  // How many bytes it is.
  size_t size = 0;
};

// Shows `stream` the sets that `bytes` begin with, each behind its length in
// two bytes: `count` of the kind `kind`. Returns how many bytes they are, or
// nothing if one is none of its kind.
template <class Codec>
std::optional<size_t> ShowSets(std::span<const uint8_t> bytes, size_t count,
                               UnitKind kind, typename Codec::Stream &stream) {
  size_t at = 0;
  for (; count > 0; --count) {
    if (bytes.size() - at < 2) return std::nullopt;
    size_t size = NumberAt(bytes.subspan(at), 2);
    at += 2;
    if (size == 0 || size > bytes.size() - at) return std::nullopt;
    std::span<const uint8_t> set = WithoutPadding(bytes.subspan(at, size));
    if (Codec::KindOf(set) != kind ||
        (kind == UnitKind::kSequenceSet && !Codec::IsSequenceSet(set)) ||
        !stream.Show(set)) {
      return std::nullopt;
    }
    at += size;
  }
  return at;
}

struct H264Codec {
  using Stream = H264Stream;
  using Writer = H264PackWriter;

  // How many bytes KindOf() needs.
  static constexpr size_t kUnitHeader = 1;

  static UnitKind KindOf(std::span<const uint8_t> unit) {
    switch (unit[0] & 0x9F) {
      case 1:
      case 5:
        return UnitKind::kSlice;
      case 7:
        return UnitKind::kSequenceSet;
      case 8:
        return UnitKind::kPictureSet;
      default:
        return UnitKind::kOther;
    }
  }

  // Whether a unit, or its first bytes, looks like a sequence set.
  static constexpr size_t kSequenceBeginning = 5;
  static bool IsSequenceSet(std::span<const uint8_t> unit) {
    // The profiles that there are (profile_idc, ITU-T H.264, annex A, G and H).
    constexpr std::array<uint8_t, 14> kProfiles = {
        66, 77, 88, 100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 144};
    return unit.size() >= kSequenceBeginning &&
           KindOf(unit) == UnitKind::kSequenceSet &&
           absl::c_linear_search(kProfiles, unit[1]) && unit.back() != 0;
  }

  // nullopt if `bytes` do not begin with one (ISO/IEC 14496-15, 5.3.3.1).
  static std::optional<Configuration<Stream>> ReadConfiguration(
      std::span<const uint8_t> bytes) {
    // Its version, and that a sequence set comes first.
    if (bytes.size() < 12 || bytes[0] != 1 || (bytes[8] & 0x9F) != 7) {
      return std::nullopt;
    }
    // The profile, flags and level should be those of the set, but some
    // programs write others. Programs and archives have such bytes too, but
    // then hardly ever a picture set behind them.
    bool is_same = std::ranges::equal(bytes.subspan(1, 3), bytes.subspan(9, 3));
    Configuration<Stream> configuration;
    size_t count = bytes[5] & 31U;
    if (count == 0) return std::nullopt;
    size_t at = 6;
    for (UnitKind kind : {UnitKind::kSequenceSet, UnitKind::kPictureSet}) {
      if (kind == UnitKind::kPictureSet) {
        if (at == bytes.size()) return std::nullopt;
        count = bytes[at++];
        if (count == 0 && !is_same) return std::nullopt;
      }
      std::optional<size_t> size = ShowSets<H264Codec>(
          bytes.subspan(at), count, kind, configuration.stream);
      if (!size.has_value()) return std::nullopt;
      at += *size;
    }
    configuration.size = at;
    return configuration;
  }
};

struct H265Codec {
  using Stream = H265Stream;
  using Writer = H265PackWriter;

  static constexpr size_t kUnitHeader = H265UnitHeader::kSize;

  static UnitKind KindOf(std::span<const uint8_t> unit) {
    std::optional<H265UnitHeader> header = ReadH265UnitHeader(unit);
    if (!header.has_value() || header->layer != 0) return UnitKind::kOther;
    if (header->is_slice()) return UnitKind::kSlice;
    if (header->type == kH265SequenceSet) return UnitKind::kSequenceSet;
    if (header->type == kH265PictureSet) return UnitKind::kPictureSet;
    return UnitKind::kOther;
  }

  // The byte after the ids has the profile (profile_tier_level, ITU-T H.265,
  // 7.3.3), of which there are 11 (annex A, G, H and I).
  static constexpr size_t kSequenceBeginning = 4;
  static bool IsSequenceSet(std::span<const uint8_t> unit) {
    return unit.size() >= kSequenceBeginning &&
           KindOf(unit) == UnitKind::kSequenceSet && (unit[2] >> 1 & 7) != 7 &&
           unit[3] >> 6 == 0 && unit[3] % 32 <= 11;
  }

  // ISO/IEC 14496-15, 8.3.3.1
  static std::optional<Configuration<Stream>> ReadConfiguration(
      std::span<const uint8_t> bytes) {
    constexpr size_t kFixed = 23;
    // Its version and the profile.
    if (bytes.size() < kFixed || bytes[0] != 1 || bytes[1] >> 6 != 0 ||
        bytes[1] % 32 > 11) {
      return std::nullopt;
    }
    Configuration<Stream> configuration;
    size_t arrays = bytes[kFixed - 1];
    // More than any file needs. Otherwise a crafted file could have each of its
    // bytes begin thousands of them.
    constexpr size_t kMostUnits = 64;
    size_t units = 0;
    size_t at = kFixed;
    bool has_sequence = false;
    bool has_picture = false;
    for (; arrays > 0; --arrays) {
      if (bytes.size() - at < 3) return std::nullopt;
      uint32_t type = bytes[at] & 63U;
      size_t count = NumberAt(bytes.subspan(at + 1), 2);
      at += 3;
      units += count;
      if (units > kMostUnits) return std::nullopt;
      bool is_sequence = type == kH265SequenceSet;
      if (is_sequence || type == kH265PictureSet) {
        std::optional<size_t> size = ShowSets<H265Codec>(
            bytes.subspan(at), count,
            is_sequence ? UnitKind::kSequenceSet : UnitKind::kPictureSet,
            configuration.stream);
        if (!size.has_value()) return std::nullopt;
        at += *size;
        (is_sequence ? has_sequence : has_picture) |= count > 0;
        continue;
      }
      // The video parameter set, and messages.
      for (; count > 0; --count) {
        if (bytes.size() - at < 2) return std::nullopt;
        size_t size = NumberAt(bytes.subspan(at), 2);
        at += 2;
        if (size < kUnitHeader || size > bytes.size() - at ||
            (bytes[at] >> 1 & 63U) != type) {
          return std::nullopt;
        }
        at += size;
      }
    }
    if (!has_sequence || !has_picture) return std::nullopt;
    configuration.size = at;
    return configuration;
  }
};

// Whether the file is units with start codes. It begins with one, but so does
// an MP4 file whose first box has a certain length. So a sequence set has to
// come soon too.
template <class Codec>
absl::StatusOr<bool> IsStream(Window &window) {
  constexpr size_t kBeginning = Codec::kSequenceBeginning;
  ASSIGN_OR_RETURN(std::span<const uint8_t> begin, window.At(0, kBefore));
  size_t zeros = 0;
  while (zeros < begin.size() && begin[zeros] == 0) ++zeros;
  if (zeros < 2 || zeros == begin.size() || begin[zeros] != 1) return false;
  for (size_t i = zeros - 2; i + 3 + kBeginning <= begin.size(); ++i) {
    if (NumberAt(begin.subspan(i), 3) == 1 &&
        Codec::IsSequenceSet(begin.subspan(i + 3, kBeginning))) {
      return true;
    }
  }
  return false;
}

// Calls `found` with each configuration, until it returns false.
template <class Codec, class Found>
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
      std::optional<Configuration<typename Codec::Stream>> configuration =
          Codec::ReadConfiguration(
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

template <class Codec>
class Packer {
 public:
  using Stream = typename Codec::Stream;
  using Writer = typename Codec::Writer;

  Packer(const Bytes &file, const VideoPackOptions &options, Writer &writer)
      : options_(options), window_(file), writer_(writer) {}

  absl::StatusOr<uint64_t> Pack() {
    ASSIGN_OR_RETURN(bool is_stream, IsStream<Codec>(window_));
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

  absl::StatusOr<bool> TakeOf(Stream &stream, uint64_t offset, uint64_t size,
                              size_t length_bytes) {
    // A file could have what looks like the start of a unit in every place. No
    // more is looked at in vain than is quick beside packing.
    if (wasted_ > options_.most_waste * offset + options_.free_waste) {
      return false;
    }
    // Sound is full of bytes that could begin a unit, and most would be long.
    for (uint64_t looked = Writer::kMostHeader; looked < size; looked *= 8) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> begin,
                       window_.At(offset, looked));
      auto beginning = writer_.Look(stream, begin, LooksOnlyForNext(offset));
      if (!beginning.may_go_on) {
        // To refuse a header takes about as long as to read so many bytes.
        constexpr size_t kRefusal = 8;
        wasted_ += std::max(beginning.read, kRefusal);
        return false;
      }
    }
    RETURN_IF_ERROR(RestUpTo(offset - length_bytes));
    ASSIGN_OR_RETURN(std::span<const uint8_t> unit, window_.At(offset, size));
    ASSIGN_OR_RETURN(bool is_taken, writer_.Slice(stream, unit, length_bytes));
    if (!is_taken) {
      // Even a short one may have taken long.
      wasted_ += std::max(size, writer_.Look(stream, unit, false).read);
    }
    return is_taken;
  }

  // Takes a set among the units.
  void Show(std::span<const uint8_t> unit) {
    // Most only say again what is known.
    if (streams_.front().Has(unit)) return;
    // It may be of another stream than the last slice, so that one is kept too.
    if (last_new_ != last_taken_) {
      streams_.insert(streams_.begin(), Stream(streams_.front()));
      last_new_ = last_taken_;
    }
    streams_.front().Show(unit);
    auto same = std::find_if(
        streams_.begin() + 1, streams_.end(),
        [&](const Stream &stream) { return stream.IsLike(streams_.front()); });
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
    RETURN_IF_ERROR(
        FindConfigurations<Codec>(window_, [&](const Stream &found) {
          if (absl::c_none_of(streams_, [&](const Stream &stream) {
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
      constexpr size_t kHeader = Codec::kUnitHeader;
      for (size_t i = 4; i + kHeader <= block.size() && size == 0; ++i) {
        if (Codec::KindOf(block.subspan(i, kHeader)) == UnitKind::kOther) {
          continue;
        }
        // Matroska may leave out a first byte that is always the same.
        length_bytes = block[i - 4] == 0 && offset + i - 4 >= given_ ? 4 : 3;
        uint64_t length = NumberAt(block.subspan(i - 3), 3);
        if (length < kHeader + 1 || length > window_.size() - offset - i ||
            offset + i - length_bytes < given_) {
          continue;
        }
        at = i;
        size = length;
      }
      if (size == 0) {
        if (offset + block.size() == window_.size()) break;
        offset += block.size() - 3 - kHeader;
        continue;
      }
      uint64_t begin = offset + at;
      UnitKind kind = Codec::KindOf(block.subspan(at, kHeader));
      // The next is looked for from the place after this one, or after it.
      offset = begin - 3;
      if (kind == UnitKind::kSlice) {
        ASSIGN_OR_RETURN(bool is_taken, Take(begin, size, length_bytes));
        if (is_taken) last_end = offset = begin + size;
      } else if (size <= kMostSet) {
        ASSIGN_OR_RETURN(std::span<const uint8_t> unit,
                         window_.At(begin, size + length_bytes + kHeader));
        // Other bytes that are taken for a set would hide the right one. So a
        // sequence set has to have a picture set behind it, and a picture set
        // has to follow another unit.
        bool has_next =
            unit.size() == size + length_bytes + kHeader &&
            Codec::KindOf(unit.last(kHeader)) == UnitKind::kPictureSet;
        unit = unit.first(size);
        if (kind == UnitKind::kSequenceSet
                ? has_next && Codec::IsSequenceSet(unit)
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
  Writer &writer_;
  // The one of the last slice that was taken is first.
  std::vector<Stream> streams_;
  // Where that slice ended.
  uint64_t last_taken_ = 0;
  // What `last_taken_` was when the first stream was made for a new set.
  std::optional<uint64_t> last_new_;
  // Up to where `writer_` has got the file.
  uint64_t given_ = 0;
  // How many bytes were read of what was no slice in the end.
  uint64_t wasted_ = 0;
};

template <class Codec>
absl::StatusOr<bool> HasVideo(const Bytes &file) {
  Window window(file);
  ASSIGN_OR_RETURN(bool is_stream, IsStream<Codec>(window));
  if (is_stream) return true;
  bool has_any = false;
  RETURN_IF_ERROR(
      FindConfigurations<Codec>(window, [&](const typename Codec::Stream &) {
        has_any = true;
        return false;
      }));
  return has_any;
}

}  // namespace

absl::StatusOr<bool> HasH264(const Bytes &file) {
  return HasVideo<H264Codec>(file);
}

absl::StatusOr<bool> HasH265(const Bytes &file) {
  return HasVideo<H265Codec>(file);
}

absl::StatusOr<uint64_t> PackVideo(const Bytes &file,
                                   const VideoPackOptions &options,
                                   H264PackWriter &writer) {
  return Packer<H264Codec>(file, options, writer).Pack();
}

absl::StatusOr<uint64_t> PackVideo(const Bytes &file,
                                   const VideoPackOptions &options,
                                   H265PackWriter &writer) {
  return Packer<H265Codec>(file, options, writer).Pack();
}

}  // namespace refold
