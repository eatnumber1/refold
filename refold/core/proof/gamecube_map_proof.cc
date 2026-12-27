// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The map of a GameCube disc (refold/gamecube_map.h).
//
// Claim: a map is read as the pieces that it was written of, however many they
// are.
//
// By induction over the pieces. The invariant is that writer and reader have
// the same place in the image and in the data. It holds at the start, where
// both are 0. Proved, for every piece of an image up to kMaxGameCubeBytes: the
// piece comes back from its numbers, so the next two places are the same again.
// That a number comes back from its bytes is short_number_proof.cc.
//
// Taken for granted: the loops in gamecube_disc.cc write and read the bytes in
// one order, which its tests show; and that a piece of data whose value is not
// read yet, and so is 0, is not refused, as `data_end` is in range.
#include <cstdint>
#include <optional>

#include "refold/core/proof/harness.h"
#include "refold/gamecube_map.h"

namespace refold {
namespace {

void Prove() {
  uint64_t begin = AnyNumber();
  uint64_t data_end = AnyNumber();
  Assume(data_end <= kMaxGameCubeBytes);
  uint8_t kind = AnyByte();
  Assume(kind <= static_cast<uint8_t>(GameCubePieceKind::kFill));
  GameCubePiece piece = {.begin = begin,
                         .size = AnyNumber(),
                         .kind = static_cast<GameCubePieceKind>(kind),
                         .value = AnyNumber()};
  Assume(piece.size != 0 && piece.size <= kMaxGameCubeBytes);
  Assume(piece.value <= kMaxGameCubeBytes);

  std::optional<GameCubePiece> back =
      DecodeGameCubePiece(CodeGameCubePiece(piece, data_end), begin, data_end);
  Check(back.has_value(), "decodes");
  if (!back.has_value()) return;
  Check(back->begin == piece.begin, "same");
  Check(back->size == piece.size, "same");
  Check(back->kind == piece.kind, "same");
  Check(back->value == piece.value, "same");
  Reached();
}

}  // namespace
}  // namespace refold

int main() {
  refold::Prove();
  return 0;
}
