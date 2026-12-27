// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of the record in cd_image_split.h: sectors that follow each other,
// as numbers and back, and where the parts of each sector are in the streams.
// That each comes back is proven (refold/core/proof/cd_runs_proof.cc), or, for
// addresses, tested with every one.
#ifndef REFOLD_CD_RUNS_H_
#define REFOLD_CD_RUNS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace refold {

// Stored records have these numbers. All but the first two have an address and
// are those of CdSectorKind (cd_sector.h).
enum class CdRunKind : uint8_t {
  // No sync pattern.
  kAudio = 0,
  // With one, and yet kept whole: it breaks a rule of its kind, or its address
  // is none.
  kWhole = 1,
  kMode0 = 2,
  kMode1 = 3,
  kMode2 = 4,
  kMode2Form1 = 5,
  kMode2Form2 = 6,
  kMode2Form2NoEdc = 7,
};

constexpr bool HasFrame(CdRunKind kind) {
  return kind != CdRunKind::kAudio && kind != CdRunKind::kWhole;
}

// What a CD can count: 100 minutes of 60 seconds of 75 frames.
inline constexpr uint64_t kCdFrames = uint64_t{100} * 60 * 75;

// The frame that a header's address means. nullopt if it is not BCD, or there
// is no such second or frame.
std::optional<uint64_t> FrameOf(const std::array<uint8_t, 3> &address);
// The address of a frame below kCdFrames.
std::array<uint8_t, 3> AddressOfFrame(uint64_t frame);

// Sectors of one kind. The frame is that of the first of them, each other has
// the next one. It is 0 for a kind without any.
struct CdRun {
  CdRunKind kind = CdRunKind::kAudio;
  uint64_t count = 0;
  uint64_t frame = 0;

  // Takes the next sector. False, and nothing changes, if it does not go on.
  bool Step(CdRunKind next_kind, uint64_t next_frame);
};

// Far more than any image has, so that no number below overflows.
inline constexpr uint64_t kMaxCdSectors = uint64_t{1} << 40;

// The frame that a run would begin with if the disc goes on as it did in the
// run before, for which `expected` was that.
uint64_t ExpectedFrame(uint64_t expected, const CdRun &run);

struct CodedCdRun {
  uint64_t count_and_kind = 0;
  // DistanceOf (refold/core/encoding.h) from the expected frame, and 0 for a
  // kind without any.
  uint64_t distance = 0;
};
constexpr CdRunKind KindOf(const CodedCdRun &coded) {
  return static_cast<CdRunKind>(coded.count_and_kind & 7);
}
CodedCdRun CodeCdRun(const CdRun &run, uint64_t expected);
// Nothing if it is empty, too long, or has frames that there are not.
std::optional<CdRun> DecodeCdRun(const CodedCdRun &coded, uint64_t expected);

// An image is stored as four streams, because each packs best by itself.
enum class CdStream : uint8_t {
  // The 2048 bytes of a sector that has an ECC for them.
  kData = 0,
  // What else there is: sectors that are kept whole, and the payload of those
  // without an ECC.
  kOther = 1,
  // The 4 bytes that say what a sector with a form is.
  kSubheaders = 2,
  kAudio = 3,
};
inline constexpr size_t kCdStreams = 4;
// Of each stream some bytes, by the number of the stream.
using CdStreamBytes = std::array<uint64_t, kCdStreams>;

// What each stream has of one sector. Its payload is what kSubheaders has and
// then what one other stream has, so at most one of those is not 0.
CdStreamBytes BytesOfSector(CdRunKind kind);

// Where the streams are after `count` more sectors.
CdStreamBytes After(CdStreamBytes places, CdRunKind kind, uint64_t count);

}  // namespace refold

#endif  // REFOLD_CD_RUNS_H_
