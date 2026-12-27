// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/chd_reader.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "libchdr/chd.h"
#include "libchdr/coretypes.h"
#include "refold/cd_sheet.h"
#include "refold/chd_track.h"
#include "refold/sdk.h"

namespace refold {
namespace {

// The fields of a header of version 5 that are read here, by their offsets.
constexpr std::string_view kMagic = "MComprHD";
constexpr size_t kHeaderBytes = 124;
constexpr uint32_t kVersion = 5;
constexpr size_t kVersionAt = 12;
constexpr size_t kFirstCodecAt = 16;
constexpr size_t kLogicalBytesAt = 32;
constexpr size_t kMapAt = 40;
constexpr size_t kMetadataAt = 48;
constexpr size_t kHunkBytesAt = 56;
constexpr size_t kUnitBytesAt = 60;
constexpr size_t kRawSha1At = 64;
constexpr size_t kSha1At = 84;

// As MAME bounds it.
constexpr uint64_t kMaxHunkBytes = 1 << 20;

constexpr size_t kMetadataHeaderBytes = 16;
constexpr uint64_t kMetadataChecked = 1;
// Far more than the tracks of a CD need.
constexpr size_t kMaxMetadata = 1024;
constexpr uint64_t kMaxMetadataBytes = 1 << 20;

// The map as libchdr decodes it: a kind, a length, an offset and a CRC for
// each hunk. The kinds below kStored are codecs.
constexpr size_t kMapEntryBytes = 12;
constexpr uint8_t kStored = 4;
constexpr uint8_t kSameAsHunk = 5;
constexpr uint8_t kInParent = 6;

uint64_t NumberAt(std::span<const uint8_t> bytes, size_t offset, size_t size) {
  uint64_t number = 0;
  for (uint8_t byte : bytes.subspan(offset, size)) number = number << 8 | byte;
  return number;
}

std::string_view TextOf(std::span<const uint8_t> bytes) {
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

// How much of `out` the file has from `offset`.
absl::StatusOr<size_t> ReadUpTo(const bedrock::FileDescriptor &file,
                                uint64_t offset, std::span<uint8_t> out) {
  size_t done = 0;
  // No file has a byte past this.
  if (offset > std::numeric_limits<int64_t>::max() - out.size()) return done;
  while (done < out.size()) {
    ASSIGN_OR_RETURN(size_t count, bedrock::syscalls::pread(
                                       file, &out[done], out.size() - done,
                                       static_cast<off_t>(offset + done)));
    if (count == 0) break;
    done += count;
  }
  return done;
}

absl::Status ReadAll(const bedrock::FileDescriptor &file, uint64_t offset,
                     std::span<uint8_t> out) {
  ASSIGN_OR_RETURN(size_t count, ReadUpTo(file, offset, out));
  if (count == out.size()) return absl::OkStatus();
  return absl::DataLossError("the CHD ends too early");
}

// Swaps the bytes of each sample: a CHD has audio in big-endian samples.
void SwapSamples(std::span<uint8_t> sector) {
  for (size_t i = 0; i + 1 < sector.size(); i += 2) {
    std::swap(sector[i], sector[i + 1]);
  }
}

bool IsZero(std::span<const uint8_t> bytes) {
  return absl::c_all_of(bytes, [](uint8_t byte) { return byte == 0; });
}

// Copies what `unit`, one of many of its size, has from `offset` to the start
// of `out`, and moves both on.
void CopyPart(std::span<const uint8_t> unit, uint64_t &offset,
              std::span<uint8_t> &out) {
  unit = unit.subspan(offset % unit.size());
  unit = unit.first(std::min(unit.size(), out.size()));
  absl::c_copy(unit, out.begin());
  out = out.subspan(unit.size());
  offset += unit.size();
}

}  // namespace

const core_file_callbacks ChdReader::kCallbacks = {
    .fsize = [](void *input) -> uint64_t {
      Input &in = *static_cast<Input *>(input);
      absl::StatusOr<struct stat> stat = bedrock::syscalls::fstat(in.file);
      if (stat.ok()) return static_cast<uint64_t>(stat->st_size);
      in.status.Update(stat.status());
      return static_cast<uint64_t>(-1);
    },
    .fread = [](void *out, size_t size, size_t count, void *input) -> size_t {
      Input &in = *static_cast<Input *>(input);
      if (size == 0) return 0;
      absl::StatusOr<size_t> got =
          ReadUpTo(in.file, in.position,
                   bedrock::SpanOf(static_cast<uint8_t *>(out), size * count));
      if (!got.ok()) {
        in.status.Update(got.status());
        return 0;
      }
      in.position += *got;
      return *got / size;
    },
    // The file is the caller's.
    .fclose = [](void *) { return 0; },
    .fseek =
        [](void *input, int64_t offset, int whence) {
          // The only one that libchdr uses.
          if (whence != SEEK_SET || offset < 0) return -1;
          static_cast<Input *>(input)->position = static_cast<uint64_t>(offset);
          return 0;
        },
};

absl::Status ChdReader::ErrorOf(chd_error error, std::string_view operation) {
  if (!input_->status.ok()) {
    return std::exchange(input_->status, absl::OkStatus());
  }
  std::string message =
      absl::StrCat(operation, ": ", chd_error_string(error), " (libchdr)");
  if (error == CHDERR_INVALID_FILE) return absl::InvalidArgumentError(message);
  if (error == CHDERR_OUT_OF_MEMORY) {
    return absl::ResourceExhaustedError(message);
  }
  if (error == CHDERR_REQUIRES_PARENT || error == CHDERR_UNSUPPORTED_VERSION ||
      error == CHDERR_UNSUPPORTED_FORMAT) {
    return absl::UnimplementedError(message);
  }
  return absl::DataLossError(message);
}

absl::StatusOr<ChdReader> ChdReader::Open(const bedrock::FileDescriptor &file) {
  ChdReader reader(std::make_unique<Input>(Input{.file = file}));
  // libchdr trusts much of what it reads, so the rest is checked here.
  std::array<uint8_t, kHeaderBytes> header;
  RETURN_IF_ERROR(reader.ReadHeader(header));
  RETURN_IF_ERROR(reader.ReadTracks(header));

  chd_file *chd = nullptr;
  chd_error error =
      chd_open_core_file_callbacks(&kCallbacks, reader.input_.get(),
                                   CHD_OPEN_READ, /*parent=*/nullptr, &chd);
  if (error != CHDERR_NONE) return reader.ErrorOf(error, "open a CHD");
  reader.chd_.reset(chd);
  RETURN_IF_ERROR(reader.CheckMap());
  return reader;
}

absl::Status ChdReader::ReadHeader(std::span<uint8_t, kHeaderBytes> header) {
  ASSIGN_OR_RETURN(size_t size, ReadUpTo(input_->file, 0, header));
  if (!absl::StartsWith(TextOf(header.first(size)), kMagic)) {
    return absl::InvalidArgumentError("not a CHD");
  }
  if (size < kVersionAt + 4) {
    return absl::DataLossError("the CHD ends too early");
  }
  if (NumberAt(header, kVersionAt, 4) != kVersion) {
    return absl::UnimplementedError("a CHD of a version other than 5");
  }
  if (size < header.size()) {
    return absl::DataLossError("the CHD ends too early");
  }
  // Such a file has no checksum of each hunk.
  if (NumberAt(header, kFirstCodecAt, 4) == 0) {
    return absl::UnimplementedError("a CHD that is not compressed");
  }
  uint64_t hunk_bytes = NumberAt(header, kHunkBytesAt, 4);
  if (NumberAt(header, kUnitBytesAt, 4) != kChdFrameBytes || hunk_bytes == 0 ||
      hunk_bytes % kChdFrameBytes != 0) {
    return absl::InvalidArgumentError("the CHD is not of a CD");
  }
  frames_ = NumberAt(header, kLogicalBytesAt, 8) / kChdFrameBytes;
  if (hunk_bytes > kMaxHunkBytes || frames_ > kChdMaxFrames) {
    return absl::DataLossError("the CHD is far longer than a CD");
  }
  hunk_frames_ = hunk_bytes / kChdFrameBytes;
  hunk_.resize(hunk_bytes);
  absl::c_copy(header.subspan<kRawSha1At, SHA1_DIGEST_SIZE>(),
               raw_sha1_.begin());

  // How many bits each number of the map has: libchdr reads up to 32.
  std::array<uint8_t, 3> bits;
  uint64_t map_offset = NumberAt(header, kMapAt, 8);
  constexpr uint64_t kBitsAt = 12;
  RETURN_IF_ERROR(
      ReadAll(input_->file, map_offset + std::min(kBitsAt, ~map_offset), bits));
  if (absl::c_any_of(bits, [](uint8_t count) { return count > 32; })) {
    return absl::DataLossError("the map of the CHD is damaged");
  }
  return absl::OkStatus();
}

absl::Status ChdReader::ReadTracks(
    std::span<const uint8_t, kHeaderBytes> header) {
  // The tag and the SHA-1 of each that the file's SHA-1 covers.
  std::vector<std::vector<uint8_t>> checked;
  uint64_t frames = 0;
  uint64_t total_bytes = 0;
  size_t count = 0;
  uint64_t offset = NumberAt(header, kMetadataAt, 8);
  while (offset != 0) {
    std::array<uint8_t, kMetadataHeaderBytes> entry;
    RETURN_IF_ERROR(ReadAll(input_->file, offset, entry));
    uint64_t size = NumberAt(entry, 5, 3);
    total_bytes += size;
    if (++count > kMaxMetadata || total_bytes > kMaxMetadataBytes) {
      return absl::DataLossError("the CHD has too much metadata");
    }
    std::vector<uint8_t> data(size);
    RETURN_IF_ERROR(ReadAll(input_->file, offset + entry.size(), data));
    if ((entry[4] & kMetadataChecked) != 0) {
      std::vector<uint8_t> &both = checked.emplace_back(&entry[0], &entry[4]);
      Sha1Digest digest = Sha1Of(data);
      both.insert(both.end(), digest.begin(), digest.end());
    }

    std::string_view tag = TextOf(entry).substr(0, 4);
    if (tag == "CHGT" || tag == "CHCD") {
      return absl::UnimplementedError("the CHD has its tracks in an old form");
    }
    bool is_gd = tag == "CHGD";
    if (is_gd || tag == "CHT2" || tag == "CHTR") {
      std::string_view text = TextOf(data);
      ASSIGN_OR_RETURN(ChdTrack track,
                       ParseChdTrack(static_cast<uint32_t>(tracks_.size() + 1),
                                     text.substr(0, text.find('\0'))));
      if (track.gd_padding.has_value() != is_gd ||
          (!tracks_.empty() && tracks_[0].gd_padding.has_value() != is_gd)) {
        return absl::DataLossError(
            "the CHD's tracks are partly those of a GD-ROM");
      }
      frames += track.padded_frames();
      image_bytes_ += track.image_bytes();
      subchannel_bytes_ += track.subchannel_bytes();
      tracks_.push_back(track);
    }
    offset = NumberAt(entry, 8, 8);
  }
  if (tracks_.empty()) {
    return absl::InvalidArgumentError("the CHD has no tracks of a CD");
  }

  absl::c_sort(checked);
  Sha1 whole;
  whole.Update(raw_sha1_);
  for (const std::vector<uint8_t> &both : checked) whole.Update(both);
  if (!absl::c_equal(whole.Finish(),
                     header.subspan<kSha1At, SHA1_DIGEST_SIZE>())) {
    return absl::DataLossError("the SHA-1 of the CHD's tracks does not match");
  }
  if (tracks_.size() > kChdMaxTracks || frames != frames_ ||
      NumberAt(header, kLogicalBytesAt, 8) != frames * kChdFrameBytes) {
    return absl::DataLossError("the CHD is not as long as its tracks");
  }
  return absl::OkStatus();
}

// libchdr follows a hunk that is the same as another without an end, and says
// that it has read one of a kind that it does not know.
absl::Status ChdReader::CheckMap() const {
  const chd_header &header = *chd_get_header(chd_.get());
  std::span<const uint8_t> map = bedrock::SpanOf(
      header.rawmap, size_t{header.totalhunks} * kMapEntryBytes);
  for (size_t i = 0; i < header.totalhunks; ++i) {
    std::span<const uint8_t> entry =
        map.subspan(i * kMapEntryBytes, kMapEntryBytes);
    uint64_t size = NumberAt(entry, 1, 3);
    uint64_t place = NumberAt(entry, 4, 6);
    if (entry[0] == kInParent) {
      return absl::UnimplementedError("the CHD needs its parent");
    }
    bool is_good = entry[0] <= kStored
                       ? size <= header.hunkbytes
                       : entry[0] == kSameAsHunk && place < i &&
                             map[place * kMapEntryBytes] <= kStored;
    if (!is_good) {
      return absl::DataLossError(
          absl::StrCat("the CHD's map is wrong for hunk ", i));
    }
  }
  return absl::OkStatus();
}

absl::Status ChdReader::Check() {
  Sha1 sha1;
  uint64_t first_frame = 0;
  bool has_unshown = false;
  for (const ChdTrack &track : tracks_) {
    for (uint64_t i = 0; i < track.padded_frames(); ++i) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> frame,
                       LoadFrame(first_frame + i));
      sha1.Update(frame);
      bool is_shown = i < track.sectors;
      std::span<const uint8_t> sector = frame.first(kChdSectorBytes);
      if (is_shown) sector = sector.subspan(track.sector_bytes);
      std::span<const uint8_t> channels = frame.subspan(kChdSectorBytes);
      if (is_shown && track.subchannel != ChdTrack::Subchannel::kNone) {
        channels = {};
      }
      if (!IsZero(sector) || !IsZero(channels)) has_unshown = true;
    }
    first_frame += track.padded_frames();
  }
  if (sha1.Finish() != raw_sha1_) {
    return absl::DataLossError("the SHA-1 of the CHD's frames does not match");
  }
  if (has_unshown) {
    return absl::UnimplementedError(
        "the CHD has data where its tracks say that there is none");
  }
  return absl::OkStatus();
}

absl::Status ChdReader::LoadHunk(uint64_t hunk) {
  if (loaded_ == hunk) return absl::OkStatus();
  loaded_.reset();
  chd_error error =
      chd_read(chd_.get(), static_cast<uint32_t>(hunk), hunk_.data());
  if (error != CHDERR_NONE) {
    return ErrorOf(error, absl::StrCat("read hunk ", hunk, " of a CHD"));
  }
  loaded_ = hunk;
  return absl::OkStatus();
}

absl::StatusOr<std::span<const uint8_t>> ChdReader::LoadFrame(uint64_t frame) {
  RETURN_IF_ERROR(LoadHunk(frame / hunk_frames_));
  return std::span(hunk_).subspan(frame % hunk_frames_ * kChdFrameBytes,
                                  kChdFrameBytes);
}

absl::Status ChdReader::Read(uint64_t offset, std::span<uint8_t> out) {
  if (offset > image_bytes_ || out.size() > image_bytes_ - offset) {
    return absl::OutOfRangeError("a read past the end of the image in a CHD");
  }
  uint64_t first_frame = 0;
  for (const ChdTrack &track : tracks_) {
    // `offset` is from the start of the track here.
    while (!out.empty() && offset < track.image_bytes()) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> frame,
                       LoadFrame(first_frame + offset / track.sector_bytes));
      std::array<uint8_t, kChdSectorBytes> sector;
      absl::c_copy(frame.first(sector.size()), sector.begin());
      if (track.type == CdSheet::TrackType::kAudio) SwapSamples(sector);
      CopyPart(std::span(sector).first(track.sector_bytes), offset, out);
    }
    if (out.empty()) return absl::OkStatus();
    offset -= track.image_bytes();
    first_frame += track.padded_frames();
  }
  return absl::OkStatus();
}

absl::Status ChdReader::ReadSubchannel(uint64_t offset,
                                       std::span<uint8_t> out) {
  if (offset > subchannel_bytes_ || out.size() > subchannel_bytes_ - offset) {
    return absl::OutOfRangeError(
        "a read past the end of the subchannel data in a CHD");
  }
  uint64_t first_frame = 0;
  for (const ChdTrack &track : tracks_) {
    // `offset` is from the start of the track's data here.
    while (!out.empty() && offset < track.subchannel_bytes()) {
      ASSIGN_OR_RETURN(std::span<const uint8_t> frame,
                       LoadFrame(first_frame + offset / kChdSubchannelBytes));
      CopyPart(frame.subspan(kChdSectorBytes), offset, out);
    }
    if (out.empty()) return absl::OkStatus();
    offset -= track.subchannel_bytes();
    first_frame += track.padded_frames();
  }
  return absl::OkStatus();
}

}  // namespace refold
