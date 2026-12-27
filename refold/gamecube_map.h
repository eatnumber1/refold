// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The steps of the map in gamecube_disc.h: a piece of an image as numbers and
// back, and the runs of padding or of one byte between the files. That each
// comes back, and that a run is what it says, is proven
// (refold/core/proof/gamecube_map_proof.cc and gap_run_proof.cc).
#ifndef REFOLD_GAMECUBE_MAP_H_
#define REFOLD_GAMECUBE_MAP_H_

#include <cstdint>
#include <optional>

namespace refold {

// Stored maps have these numbers.
enum class DiscPieceKind : uint8_t { kData = 0, kPadding = 1, kFill = 2 };

// A stretch of the image.
struct DiscPiece {
  uint64_t begin = 0;
  uint64_t size = 0;
  DiscPieceKind kind = DiscPieceKind::kData;
  // Of kData, where it is in the data; of kFill, the byte.
  uint64_t value = 0;
};

// Far more than any image has, so that no number below overflows.
inline constexpr uint64_t kMaxDiscBytes = uint64_t{1} << 60;

struct CodedDiscPiece {
  uint64_t size_and_kind = 0;
  // Of kData, DistanceOf (refold/core/encoding.h) from `data_end`; of kFill,
  // the byte.
  uint64_t value = 0;
};

// `data_end` is where the data piece before this one ends in the data.
CodedDiscPiece CodeDiscPiece(const DiscPiece &piece, uint64_t data_end);
// The piece that begins at `begin`. Nothing if it is empty or too large, or its
// kind is unknown.
std::optional<DiscPiece> DecodeDiscPiece(CodedDiscPiece coded, uint64_t begin,
                                         uint64_t data_end);

// Bytes that follow each other and are all padding, or all the same, or both.
struct GapRun {
  uint64_t size = 1;
  uint8_t byte = 0;
  bool is_padding = false;
  bool is_fill = true;

  // The run of one byte, where the disc's padding would have `padding`.
  static GapRun Start(uint8_t actual, uint8_t padding);
  // Takes the next byte. False, and nothing changes, if it does not go on.
  bool Step(uint8_t actual, uint8_t padding);
};

}  // namespace refold

#endif  // REFOLD_GAMECUBE_MAP_H_
