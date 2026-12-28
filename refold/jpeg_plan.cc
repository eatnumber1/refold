// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/jpeg_plan.h"

#include <cstdint>
#include <optional>
#include <span>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "refold/contents.h"
#include "refold/core/bytes.h"
#include "refold/core/recipe.h"
#include "refold/jpeg_pack.h"
#include "refold/jpeg_scans.h"
#include "refold/jpeg_scans_writer.h"
#include "refold/jpeg_writer.h"
#include "refold/object_plan.h"
#include "refold/scratch.h"

namespace refold {
namespace {

// One byte of so many has to be saved.
constexpr uint64_t kLeastShare = 1000;

struct Parts {
  const Bytes *rest = nullptr;
  const Bytes *record = nullptr;
};

// Calls `write` with two empty files that it fills.
absl::StatusOr<Parts> MakeParts(
    Scratch &scratch,
    absl::FunctionRef<absl::Status(const bedrock::FileDescriptor &,
                                   const bedrock::FileDescriptor &)>
        write) {
  Parts parts;
  ASSIGN_OR_RETURN(
      parts.rest, scratch.MakeFile([&](const bedrock::FileDescriptor &rest_file)
                                       -> absl::Status {
        ASSIGN_OR_RETURN(
            parts.record,
            scratch.MakeFile([&](const bedrock::FileDescriptor &record_file) {
              return write(rest_file, record_file);
            }));
        return absl::OkStatus();
      }));
  return parts;
}

}  // namespace

absl::StatusOr<std::optional<ObjectPlan>> PlanJpeg(const Bytes &file,
                                                   Scratch &scratch,
                                                   ContainerPlanner plan_inner,
                                                   JpegFacts &facts) {
  // Pictures with several scans first get one, so that they are as the others.
  JpegScansFacts several;
  ASSIGN_OR_RETURN(
      Parts scans,
      MakeParts(scratch,
                [&](const bedrock::FileDescriptor &rest,
                    const bedrock::FileDescriptor &record) -> absl::Status {
                  ASSIGN_OR_RETURN(several,
                                   WriteJpegScans({}, file, rest, record));
                  return absl::OkStatus();
                }));
  bool has_scans = several.pictures != 0;
  const Bytes &plain = has_scans ? *scans.rest : file;
  JpegPackOptions options;
  JpegPackFacts packed;
  ASSIGN_OR_RETURN(
      Parts parts,
      MakeParts(scratch,
                [&](const bedrock::FileDescriptor &rest,
                    const bedrock::FileDescriptor &record) -> absl::Status {
                  ASSIGN_OR_RETURN(
                      packed, WriteJpegPack(scratch.computing(), options, plain,
                                            rest, record));
                  return absl::OkStatus();
                }));
  uint64_t record_bytes =
      packed.record_bytes + (has_scans ? scans.record->size() : 0);
  uint64_t stored = parts.rest->size() + record_bytes;
  if (stored + file.size() / kLeastShare >= file.size()) return std::nullopt;
  ++facts.files;
  facts.pictures += packed.pictures;
  // More is not in the rest than before.
  facts.scan_bytes += file.size() - parts.rest->size();
  facts.record_bytes += record_bytes;
  ObjectPlan plan(scratch);
  // A photo may have a film behind it, and a PDF has text.
  const Content content = {
      .name = "rest", .bytes = parts.rest, .has_gaps = true};
  ASSIGN_OR_RETURN(ObjectId rest_id,
                   PlanContents(plan, std::span(&content, 1), plan_inner));
  ASSIGN_OR_RETURN(ObjectId record_id, plan.Keep(*parts.record));
  ASSIGN_OR_RETURN(
      ObjectId plain_id,
      plan.Make({.function = scratch.Keep(JpegPackFunctionOf(options.level)),
                 .parameters = "",
                 .inputs = {rest_id, record_id}},
                plain));
  if (!has_scans) return plan;
  ASSIGN_OR_RETURN(ObjectId scans_id, plan.Keep(*scans.record));
  RETURN_IF_ERROR(plan.Make({.function = scratch.Keep(JpegScansFunction()),
                             .parameters = "",
                             .inputs = {plain_id, scans_id}},
                            file)
                      .status());
  return plan;
}

}  // namespace refold
