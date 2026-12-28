// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/scratch.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/computing.h"
#include "refold/core/mode.h"
#include "refold/core/pieces.h"
#include "refold/scratch_file.h"

namespace refold {

absl::StatusOr<std::unique_ptr<Scratch>> Scratch::Make(std::string directory,
                                                       uint64_t most_unpacked,
                                                       Mode mode) {
  ASSIGN_OR_RETURN(std::unique_ptr<ScratchFile> file,
                   ScratchFile::Make(std::move(directory)));
  ScratchFile &its_file = *file;
  ASSIGN_OR_RETURN(std::unique_ptr<Computing> computing, Computing::Create());
  Computing &its_computing = *computing;
  // The constructor is private.
  return std::unique_ptr<Scratch>(
      new Scratch(std::move(file), its_file, std::move(computing),
                  its_computing, most_unpacked, nullptr, mode));
}

const Function *absl_nonnull Scratch::Keep(
    std::unique_ptr<const Function> function) {
  std::pair<std::string, uint32_t> key(function->name(), function->version());
  return functions_.try_emplace(std::move(key), std::move(function))
      .first->second.get();
}

bool Scratch::TakeUnpacked(uint64_t bytes) {
  if (bytes > unpacked_left_) return false;
  unpacked_left_ -= bytes;
  return true;
}

}  // namespace refold
