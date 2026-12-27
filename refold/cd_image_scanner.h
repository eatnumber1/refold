// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Counts what a raw image of a CD, or of one of its tracks, is made of, in one
// pass over its bytes: how much of it refold/cd_sector.h can rebuild, and how
// small its audio is as FLAC.
#ifndef REFOLD_CD_IMAGE_SCANNER_H_
#define REFOLD_CD_IMAGE_SCANNER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "FLAC/stream_encoder.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/cd_sector.h"

namespace refold {

// Whether a file is worth scanning: it begins with the sync pattern of a data
// sector, or it is whole 2352-byte sectors long and `name` ends in .bin or
// .img. Audio has nothing of its own to be recognised by.
bool MayBeRawCdImage(std::span<const uint8_t> front, uint64_t size,
                     std::string_view name);

// Sectors of a kind with an EDC and an ECC. `exact` are those that can be
// rebuilt. A sector with several faults is in several counts.
struct CdCodedCounts {
  uint64_t sectors = 0;
  uint64_t exact = 0;
  uint64_t wrong_edc = 0;
  uint64_t wrong_ecc = 0;
  uint64_t wrong_edc_and_ecc = 0;
  uint64_t wrong_zeros = 0;

  CdCodedCounts &operator+=(const CdCodedCounts &other);
  bool operator==(const CdCodedCounts &) const = default;
};

struct CdImageCounts {
  // From one sector to the next: 2352, and 96 or 16 more if each sector is
  // followed by subchannel data. That is only found out if the file begins
  // with two data sectors.
  uint64_t stride = 0;
  uint64_t sectors = 0;
  // After the last whole sector.
  uint64_t trailing_bytes = 0;

  // Without a sync pattern: audio, if this is an image of a CD.
  uint64_t audio_sectors = 0;
  // Those of them that are all zeros.
  uint64_t silent_sectors = 0;
  // Those of them that are at least twice as smooth with the bytes of each
  // sample swapped: big-endian audio. flac_bytes takes them as they are.
  uint64_t big_endian_sectors = 0;
  // All of them as one FLAC stream at libFLAC's default level.
  uint64_t flac_bytes = 0;

  // With one. By what the sectors claim to be (CdSectorCheck).
  uint64_t mode0_sectors = 0;
  uint64_t mode0_not_zero = 0;
  CdCodedCounts mode1;
  CdCodedCounts form1;
  uint64_t form2_sectors = 0;
  uint64_t form2_exact = 0;
  uint64_t form2_zero_edc = 0;
  uint64_t form2_wrong_edc = 0;
  uint64_t formless_sectors = 0;
  uint64_t unknown_mode_sectors = 0;

  // The address in each header. In place: the sector's position in the file
  // and the 150 sectors before it on the disc.
  uint64_t addresses_in_place = 0;
  uint64_t addresses_elsewhere = 0;
  uint64_t addresses_not_bcd = 0;
  // Those that are not as far from their position as the address before.
  uint64_t address_jumps = 0;

  // Sectors whose subchannel data is all zeros, where the stride has any.
  uint64_t empty_subchannels = 0;

  // Adds up several images, the first to counts of no sectors. The stride
  // becomes 0 if they differ in it.
  CdImageCounts &operator+=(const CdImageCounts &other);
  bool operator==(const CdImageCounts &) const = default;
};

class CdImageScanner {
 public:
  // The next bytes of the file, as many as there are. The scanner is of no
  // more use after an error, which only libFLAC can cause.
  absl::Status Update(std::span<const uint8_t> data);

  // After the last bytes.
  absl::StatusOr<CdImageCounts> Finish();

 private:
  struct DeleteEncoder {
    void operator()(FLAC__StreamEncoder *absl_nonnull encoder) const {
      FLAC__stream_encoder_delete(encoder);
    }
  };

  // Scans the whole sectors in buffer_ and leaves the rest there.
  absl::Status ScanBuffer();
  absl::Status ScanAudio(CdSector sector);
  void ScanAddress(const CdAddress &address);

  CdImageCounts counts_;
  std::vector<uint8_t> buffer_;
  // Of the last address that was BCD: how far it was from its position.
  std::optional<int64_t> address_offset_;
  // From the first audio sector on.
  std::unique_ptr<FLAC__StreamEncoder, DeleteEncoder> encoder_;
  // What encoder_ wrote. It has the address of this, so that the scanner can
  // be moved.
  std::unique_ptr<uint64_t> flac_bytes_ = std::make_unique<uint64_t>(0);
};

}  // namespace refold

#endif  // REFOLD_CD_IMAGE_SCANNER_H_
