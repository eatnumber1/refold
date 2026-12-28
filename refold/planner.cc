// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/planner.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/gate.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/join_function.h"
#include "refold/store.h"

namespace refold {

Conversion ConversionOf(const ObjectId &object,
                        std::shared_ptr<const Bytes> original,
                        const Making &making) {
  uint64_t size = original->size();
  return {.recipe = {.object = object,
                     .size = size,
                     .function = std::string(making.function->name()),
                     .version = making.function->version(),
                     .parameters = making.parameters,
                     .inputs = making.inputs},
          .original = std::move(original)};
}

namespace {

absl::Status CheckCoverage(const Bytes &file,
                           std::span<const PlannedPiece> pieces) {
  Coverage coverage = {.size = file.size()};
  for (const PlannedPiece &piece : pieces) {
    if (!coverage.Step(piece.size)) {
      return absl::InvalidArgumentError(
          "A piece is empty or goes beyond the file's end");
    }
  }
  if (coverage.covered != coverage.size) {
    return absl::InvalidArgumentError("The pieces end before the file does");
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<uint64_t> TryPieces(
    const std::shared_ptr<const Bytes> &file,
    std::span<const PlannedPiece> pieces,
    const absl::flat_hash_map<ObjectId, std::shared_ptr<const Bytes>>
        &objects) {
  RETURN_IF_ERROR(CheckCoverage(*file, pieces));
  std::vector<uint8_t> room(size_t{1} << 21);
  uint64_t offset = 0;
  uint64_t made = 0;
  for (const PlannedPiece &piece : pieces) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Slice(file, offset, piece.size));
    offset += piece.size;
    if (!piece.making.has_value()) continue;
    std::vector<std::shared_ptr<const Bytes>> inputs;
    for (const ObjectId &id : piece.making->inputs) {
      auto input = objects.find(id);
      if (input == objects.end()) {
        return absl::InvalidArgumentError("A piece needs an unknown object");
      }
      inputs.push_back(input->second);
    }
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> rebuilt,
                     piece.making->function->Open(piece.making->parameters,
                                                  std::move(inputs)));
    Comparison comparison = Compare(*bytes, *rebuilt, room);
    if (!comparison.same.has_value()) {
      RETURN_IF_ERROR(comparison.original);
      return comparison.rebuilt;
    }
    made += piece.size;
  }
  return made;
}

absl::StatusOr<ObjectId> Planner::Add(const std::shared_ptr<const Bytes> &file,
                                      std::span<const PlannedPiece> pieces) {
  RETURN_IF_ERROR(CheckCoverage(*file, pieces));
  std::vector<Conversion> conversions;
  std::vector<ObjectId> parts;
  uint64_t offset = 0;
  for (const PlannedPiece &piece : pieces) {
    ASSIGN_OR_RETURN(std::shared_ptr<const Bytes> bytes,
                     Slice(file, offset, piece.size));
    offset += piece.size;
    if (!piece.making.has_value()) {
      ASSIGN_OR_RETURN(ObjectId id, store_.Put(*bytes));
      parts.push_back(id);
      continue;
    }
    ASSIGN_OR_RETURN(ObjectId id, IdOf(*bytes));
    conversions.push_back(ConversionOf(id, std::move(bytes), *piece.making));
    parts.push_back(id);
  }
  ObjectId whole;
  if (parts.size() == 1) {
    whole = parts.front();
  } else {
    ASSIGN_OR_RETURN(whole, IdOf(*file));
    conversions.push_back(ConversionOf(
        whole, file,
        {.function = JoinFunction(), .parameters = "", .inputs = parts}));
  }
  for (Conversion &conversion : conversions) {
    if (planned_.insert(conversion.recipe.object).second) {
      plan_.push_back(std::move(conversion));
    }
  }
  return whole;
}

absl::Status Planner::Commit() {
  std::vector<Conversion> plan = std::exchange(plan_, {});
  planned_.clear();
  return store_.Commit(plan);
}

}  // namespace refold
