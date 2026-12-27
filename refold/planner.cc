// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/planner.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/core/recipe.h"
#include "refold/functions.h"
#include "refold/store.h"

namespace refold {

namespace {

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

}  // namespace

absl::StatusOr<ObjectId> Planner::Add(const std::shared_ptr<const Bytes> &file,
                                      std::span<const PlannedPiece> pieces) {
  Coverage coverage = {.size = file->size()};
  for (const PlannedPiece &piece : pieces) {
    if (!coverage.Step(piece.size)) {
      return absl::InvalidArgumentError(
          "A piece is empty or goes beyond the file's end");
    }
  }
  if (coverage.covered != coverage.size) {
    return absl::InvalidArgumentError("The pieces end before the file does");
  }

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
