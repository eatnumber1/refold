// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/cd_image_scanner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>

#include "FLAC/format.h"
#include "FLAC/ordinals.h"
#include "FLAC/stream_encoder.h"
#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/cd_sector.h"

namespace refold {
namespace {

// A sector alone, with the P and Q subchannels (16 bytes), and with all eight
// (96 bytes).
constexpr std::array<size_t, 3> kStrides = {2352, 2368, 2448};
// What StrideOf looks at.
constexpr size_t kStrideFront = kStrides.back() + kCdSync.size();

constexpr unsigned kChannels = 2;
constexpr unsigned kSamples = kCdSectorBytes / 4;
using Samples = std::array<FLAC__int32, size_t{kChannels} * kSamples>;

// 75 frames to a second (ECMA-130, section 14.2). The first sector of the
// program area has the address 00:02:00.
constexpr int64_t kFramesPerSecond = 75;
constexpr int64_t kFirstAddress = 2 * kFramesPerSecond;

bool HasSyncAt(std::span<const uint8_t> front, size_t offset) {
  return front.size() >= offset + kCdSync.size() &&
         absl::c_equal(front.subspan(offset, kCdSync.size()), kCdSync);
}

size_t StrideOf(std::span<const uint8_t> front) {
  if (HasSyncAt(front, 0)) {
    for (size_t stride : kStrides) {
      if (HasSyncAt(front, stride)) return stride;
    }
  }
  return kCdSectorBytes;
}

bool AllZero(std::span<const uint8_t> bytes) {
  return absl::c_all_of(bytes, [](uint8_t byte) { return byte == 0; });
}

std::optional<int64_t> FromBcd(uint8_t byte) {
  if (byte >> 4 > 9 || (byte & 0xF) > 9) return std::nullopt;
  return (byte >> 4) * 10 + (byte & 0xF);
}

// The address as a number of frames.
std::optional<int64_t> FramesOf(const CdAddress &address) {
  std::optional<int64_t> minute = FromBcd(address[0]);
  std::optional<int64_t> second = FromBcd(address[1]);
  std::optional<int64_t> frame = FromBcd(address[2]);
  if (!minute.has_value() || !second.has_value() || !frame.has_value() ||
      *second >= 60 || *frame >= kFramesPerSecond) {
    return std::nullopt;
  }
  return (*minute * 60 + *second) * kFramesPerSecond + *frame;
}

void CountCoded(const CdSectorCheck &check, CdCodedCounts &counts) {
  ++counts.sectors;
  if (check.edc_ok && check.ecc_ok && check.zeros_ok) ++counts.exact;
  if (!check.edc_ok) ++counts.wrong_edc;
  if (!check.ecc_ok) ++counts.wrong_ecc;
  if (!check.edc_ok && !check.ecc_ok) ++counts.wrong_edc_and_ecc;
  if (!check.zeros_ok) ++counts.wrong_zeros;
}

void CountData(CdSector sector, const CdSectorCheck &check,
               CdImageCounts &counts) {
  switch (check.claimed) {
    case CdSectorKind::kRaw:
      ++counts.unknown_mode_sectors;
      return;
    case CdSectorKind::kMode0:
      ++counts.mode0_sectors;
      if (!check.zeros_ok) ++counts.mode0_not_zero;
      return;
    case CdSectorKind::kMode1:
      CountCoded(check, counts.mode1);
      return;
    case CdSectorKind::kMode2Form1:
      CountCoded(check, counts.form1);
      return;
    case CdSectorKind::kMode2Form2:
    case CdSectorKind::kMode2Form2NoEdc:
      ++counts.form2_sectors;
      if (check.edc_ok) {
        ++counts.form2_exact;
      } else if (KindOfCdSector(sector) == CdSectorKind::kMode2Form2NoEdc) {
        ++counts.form2_zero_edc;
      } else {
        ++counts.form2_wrong_edc;
      }
      return;
    case CdSectorKind::kMode2:
      ++counts.formless_sectors;
      return;
  }
}

FLAC__StreamEncoderWriteStatus CountWritten(
    const FLAC__StreamEncoder * /*encoder*/, const FLAC__byte /*buffer*/[],
    size_t bytes, uint32_t /*samples*/, uint32_t /*frame*/, void *client) {
  *static_cast<uint64_t *>(client) += bytes;
  return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

// The samples of an audio sector whose low bytes are at `low` in each pair.
Samples SamplesOf(CdSector sector, size_t low) {
  Samples samples;
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i] = static_cast<int16_t>(sector[2 * i + low] |
                                      unsigned{sector[2 * i + 1 - low]} << 8);
  }
  return samples;
}

// The sum of the steps from each sample to the next of its channel.
int64_t Roughness(const Samples &samples) {
  int64_t sum = 0;
  for (size_t i = kChannels; i < samples.size(); ++i) {
    sum += std::abs(samples[i] - samples[i - kChannels]);
  }
  return sum;
}

absl::Status EncoderError(const FLAC__StreamEncoder &encoder) {
  return absl::InternalError(absl::StrCat(
      "libFLAC: ", FLAC__stream_encoder_get_resolved_state_string(&encoder)));
}

}  // namespace

CdCodedCounts &CdCodedCounts::operator+=(const CdCodedCounts &other) {
  sectors += other.sectors;
  exact += other.exact;
  wrong_edc += other.wrong_edc;
  wrong_ecc += other.wrong_ecc;
  wrong_edc_and_ecc += other.wrong_edc_and_ecc;
  wrong_zeros += other.wrong_zeros;
  return *this;
}

CdImageCounts &CdImageCounts::operator+=(const CdImageCounts &other) {
  if (sectors == 0) stride = other.stride;
  if (other.sectors != 0 && stride != other.stride) stride = 0;
  sectors += other.sectors;
  trailing_bytes += other.trailing_bytes;
  audio_sectors += other.audio_sectors;
  silent_sectors += other.silent_sectors;
  big_endian_sectors += other.big_endian_sectors;
  flac_bytes += other.flac_bytes;
  mode0_sectors += other.mode0_sectors;
  mode0_not_zero += other.mode0_not_zero;
  mode1 += other.mode1;
  form1 += other.form1;
  form2_sectors += other.form2_sectors;
  form2_exact += other.form2_exact;
  form2_zero_edc += other.form2_zero_edc;
  form2_wrong_edc += other.form2_wrong_edc;
  formless_sectors += other.formless_sectors;
  unknown_mode_sectors += other.unknown_mode_sectors;
  addresses_in_place += other.addresses_in_place;
  addresses_elsewhere += other.addresses_elsewhere;
  addresses_not_bcd += other.addresses_not_bcd;
  address_jumps += other.address_jumps;
  empty_subchannels += other.empty_subchannels;
  return *this;
}

bool MayBeRawCdImage(std::span<const uint8_t> front, uint64_t size,
                     std::string_view name) {
  if (HasSyncAt(front, 0)) return true;
  return size != 0 && size % kCdSectorBytes == 0 &&
         (absl::EndsWithIgnoreCase(name, ".bin") ||
          absl::EndsWithIgnoreCase(name, ".img"));
}

absl::Status CdImageScanner::Update(std::span<const uint8_t> data) {
  while (!data.empty()) {
    // Up to the next whole sector, or first to what the stride is found from.
    size_t wanted = counts_.stride == 0 ? kStrideFront : counts_.stride;
    size_t count = std::min(data.size(), wanted - buffer_.size());
    std::span<const uint8_t> part = data.first(count);
    buffer_.insert(buffer_.end(), part.begin(), part.end());
    data = data.subspan(count);
    if (buffer_.size() == wanted) RETURN_IF_ERROR(ScanBuffer());
  }
  return absl::OkStatus();
}

absl::StatusOr<CdImageCounts> CdImageScanner::Finish() {
  RETURN_IF_ERROR(ScanBuffer());
  counts_.trailing_bytes = buffer_.size();
  if (encoder_ != nullptr && !FLAC__stream_encoder_finish(encoder_.get())) {
    return EncoderError(*encoder_);
  }
  counts_.flac_bytes = *flac_bytes_;
  return counts_;
}

absl::Status CdImageScanner::ScanBuffer() {
  if (counts_.stride == 0) counts_.stride = StrideOf(buffer_);
  std::span<const uint8_t> left = buffer_;
  while (left.size() >= counts_.stride) {
    CdSector sector = left.first<kCdSectorBytes>();
    std::span<const uint8_t> subchannel =
        left.first(counts_.stride).subspan(kCdSectorBytes);
    CdSectorCheck check = CheckCdSector(sector);
    if (check.has_sync) {
      CountData(sector, check, counts_);
      ScanAddress(CdAddressOf(sector));
    } else {
      RETURN_IF_ERROR(ScanAudio(sector));
    }
    if (!subchannel.empty() && AllZero(subchannel)) {
      ++counts_.empty_subchannels;
    }
    ++counts_.sectors;
    left = left.subspan(counts_.stride);
  }
  buffer_.erase(buffer_.begin(),
                buffer_.end() - static_cast<ptrdiff_t>(left.size()));
  return absl::OkStatus();
}

absl::Status CdImageScanner::ScanAudio(CdSector sector) {
  ++counts_.audio_sectors;
  if (AllZero(sector)) ++counts_.silent_sectors;
  if (encoder_ == nullptr) {
    encoder_.reset(FLAC__stream_encoder_new());
    if (encoder_ == nullptr) {
      return absl::ResourceExhaustedError("No memory for a FLAC encoder");
    }
    // The settings of a new encoder are those of CD audio at level 5.
    FLAC__StreamEncoderInitStatus init = FLAC__stream_encoder_init_stream(
        encoder_.get(), CountWritten, /*seek_callback=*/nullptr,
        /*tell_callback=*/nullptr, /*metadata_callback=*/nullptr,
        flac_bytes_.get());
    if (init != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
      return absl::InternalError(
          absl::StrCat("libFLAC: cannot start an encoder, status ", init));
    }
  }

  // Most images have it little-endian.
  Samples samples = SamplesOf(sector, /*low=*/0);
  int64_t swapped = Roughness(SamplesOf(sector, /*low=*/1));
  if (2 * swapped < Roughness(samples)) ++counts_.big_endian_sectors;
  if (!FLAC__stream_encoder_process_interleaved(encoder_.get(), samples.data(),
                                                kSamples)) {
    return EncoderError(*encoder_);
  }
  return absl::OkStatus();
}

void CdImageScanner::ScanAddress(const CdAddress &address) {
  std::optional<int64_t> frames = FramesOf(address);
  if (!frames.has_value()) {
    ++counts_.addresses_not_bcd;
    return;
  }
  int64_t offset =
      *frames - static_cast<int64_t>(counts_.sectors) - kFirstAddress;
  if (offset == 0) {
    ++counts_.addresses_in_place;
  } else {
    ++counts_.addresses_elsewhere;
  }
  if (address_offset_.has_value() && *address_offset_ != offset) {
    ++counts_.address_jumps;
  }
  address_offset_ = offset;
}

}  // namespace refold
