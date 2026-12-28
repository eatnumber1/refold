// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/pieces.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"

namespace refold {
namespace {

void AppendRaw(std::vector<Piece> &pieces, uint64_t size, absl::Status reason) {
  if (!pieces.empty() && !pieces.back().derivation.has_value() &&
      pieces.back().reason == reason) {
    pieces.back().size += size;
    return;
  }
  pieces.push_back(
      {.size = size, .derivation = {}, .reason = std::move(reason)});
}

Comparison CompareDerived(const Bytes &expected, const Derivation &derivation,
                          std::span<uint8_t> room) {
  absl::StatusOr<std::shared_ptr<const Bytes>> rebuilt = OpenKeeping(
      derivation.function, derivation.parameters, derivation.inputs);
  if (!rebuilt.ok()) {
    return {.same = std::nullopt,
            .original = absl::OkStatus(),
            .rebuilt = rebuilt.status()};
  }
  return Compare(expected, **rebuilt, room);
}

}  // namespace

Function::~Function() = default;
Splitter::~Splitter() = default;

absl::StatusOr<std::shared_ptr<const Bytes>> OpenKeeping(
    std::shared_ptr<const Function> function, std::string_view parameters,
    std::vector<std::shared_ptr<const Bytes>> inputs) {
  ASSIGN_OR_RETURN(std::unique_ptr<const Bytes> opened,
                   function->Open(parameters, Borrowed(inputs)));
  // What was opened goes before what it reads.
  return std::shared_ptr<const Bytes>(
      opened.release(), [kept = std::move(inputs), maker = std::move(function)](
                            const Bytes *made) { delete made; });
}

bool Coverage::Step(uint64_t piece) {
  if (piece == 0 || piece > size - covered) return false;
  covered += piece;
  return true;
}

absl::StatusOr<std::vector<Piece>> CheckPieces(
    const std::shared_ptr<const Bytes> &container, std::vector<Piece> proposed,
    std::span<uint8_t> room) {
  std::vector<Piece> pieces;
  Coverage coverage = {.size = container->size(), .covered = 0};
  for (Piece &piece : proposed) {
    uint64_t offset = coverage.covered;
    if (!coverage.Step(piece.size)) {
      return absl::InternalError(absl::StrCat(
          "A piece of ", piece.size, " bytes was proposed at offset ", offset,
          " of a container of ", coverage.size));
    }
    if (!piece.derivation.has_value()) {
      AppendRaw(pieces, piece.size, std::move(piece.reason));
      continue;
    }
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> expected,
                     Slice(container, offset, piece.size));
    Comparison comparison = CompareDerived(*expected, *piece.derivation, room);
    RETURN_IF_ERROR(comparison.original);
    if (comparison.same.has_value()) {
      pieces.push_back(std::move(piece));
    } else {
      AppendRaw(pieces, piece.size, std::move(comparison.rebuilt));
    }
  }
  uint64_t left = coverage.size - coverage.covered;
  if (coverage.Step(left)) {
    AppendRaw(pieces, left,
              absl::DataLossError("No piece was found for these bytes"));
  }
  return pieces;
}

}  // namespace refold
