// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/iso_plan.h"

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/join.h"
#include "refold/iso_image.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {

absl::StatusOr<std::optional<ObjectPlan>> PlanIso(const Bytes &image,
                                                  Scratch &scratch,
                                                  ContainerPlanner plan_file,
                                                  IsoFacts &facts) {
  ASSIGN_OR_RETURN(std::optional<std::vector<IsoFile>> files,
                   FindIsoFiles(image));
  if (!files.has_value() || files->empty()) return std::nullopt;
  std::vector<Content> contents;
  uint64_t end = 0;
  // The descriptors, the directories, and what fills up sectors.
  auto add_rest = [&](uint64_t to) -> absl::Status {
    if (to == end) return absl::OkStatus();
    Content &rest = contents.emplace_back();
    ASSIGN_OR_RETURN(rest.bytes,
                     scratch.objects().AddSlice(image, end, to - end));
    return absl::OkStatus();
  };
  for (IsoFile &file : *files) {
    RETURN_IF_ERROR(add_rest(file.offset));
    Content &content = contents.emplace_back();
    content.name = std::move(file.name);
    ASSIGN_OR_RETURN(content.bytes,
                     scratch.objects().AddSlice(image, file.offset, file.size));
    end = file.offset + file.size;
    ++facts.files;
    facts.file_bytes += file.size;
  }
  RETURN_IF_ERROR(add_rest(image.size()));
  ++facts.images;
  ObjectPlan plan(scratch);
  RETURN_IF_ERROR(PlanContents(plan, contents, plan_file).status());
  // Files that are nearly the same may lie in one block of the image, and not
  // in one of the files.
  ObjectPlan whole(scratch);
  uint64_t size = image.size();
  RETURN_IF_ERROR(whole.Pack(image, std::span(&size, 1)).status());
  if (!plan.IsBetterThan(whole.stored_bytes())) return whole;
  return plan;
}

}  // namespace refold
