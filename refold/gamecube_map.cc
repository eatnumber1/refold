// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/gamecube_map.h"

#include <cstdint>
#include <optional>

#include "refold/core/encoding.h"

namespace refold {
namespace {

constexpr unsigned kKindBits = 2;

}  // namespace

CodedGameCubePiece CodeGameCubePiece(const GameCubePiece &piece,
                                     uint64_t data_end) {
  CodedGameCubePiece coded = {
      .size_and_kind =
          (piece.size << kKindBits) | static_cast<uint64_t>(piece.kind),
      .value = piece.value};
  if (piece.kind == GameCubePieceKind::kData) {
    coded.value = DistanceOf(data_end, piece.value);
  }
  return coded;
}

std::optional<GameCubePiece> DecodeGameCubePiece(CodedGameCubePiece coded,
                                                 uint64_t begin,
                                                 uint64_t data_end) {
  uint64_t kind = coded.size_and_kind & ((uint64_t{1} << kKindBits) - 1);
  GameCubePiece piece = {.begin = begin,
                         .size = coded.size_and_kind >> kKindBits,
                         .kind = static_cast<GameCubePieceKind>(kind),
                         .value = coded.value};
  if (kind > static_cast<uint64_t>(GameCubePieceKind::kFill) ||
      piece.size == 0 || piece.size > kMaxGameCubeBytes) {
    return std::nullopt;
  }
  if (piece.kind == GameCubePieceKind::kData) {
    piece.value = PlaceAt(data_end, coded.value);
    if (piece.value > kMaxGameCubeBytes) return std::nullopt;
  }
  return piece;
}

GapRun GapRun::Start(uint8_t actual, uint8_t padding) {
  return {.size = 1,
          .byte = actual,
          .is_padding = actual == padding,
          .is_fill = true};
}

bool GapRun::Step(uint8_t actual, uint8_t padding) {
  bool still_padding = is_padding && actual == padding;
  bool still_fill = is_fill && actual == byte;
  if (!still_padding && !still_fill) return false;
  is_padding = still_padding;
  is_fill = still_fill;
  ++size;
  return true;
}

}  // namespace refold
