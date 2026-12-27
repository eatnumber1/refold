// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/note.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/encoding.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

// The numbers are the versions of these forms.
constexpr std::string_view kRootMagic = "refold root 1\n";
constexpr std::string_view kFormerMagic = "refold former 1\n";

// 0 or 1: anything else is not what was written.
bool TakeFlag(Decoder &decoder) {
  uint64_t number = decoder.Number();
  if (number > 1) decoder.ok = false;
  return number == 1;
}

}  // namespace

std::string EncodeRoot(const Root &root) {
  std::string out(kRootMagic);
  AppendId(out, root.object);
  AppendNumber(out, root.is_manifest ? 1 : 0);
  AppendHash(out);
  return out;
}

std::string EncodeFormer(const Former &former) {
  std::string out(kFormerMagic);
  AppendId(out, former.object);
  AppendNumber(out, former.has_bytes ? 1 : 0);
  AppendText(out,
             former.recipe.has_value() ? EncodeRecipe(*former.recipe) : "");
  AppendHash(out);
  return out;
}

absl::StatusOr<Root> DecodeRoot(std::string_view bytes) {
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a root is wrong");
  }
  Decoder decoder = {.left = bytes};
  bool known = decoder.Bytes(kRootMagic.size()) == kRootMagic;
  Root root;
  root.object = TakeId(decoder);
  root.is_manifest = TakeFlag(decoder);
  if (!known || !decoder.ok || !decoder.left.empty()) {
    return absl::DataLossError("A root is of a form that is not known");
  }
  return root;
}

absl::StatusOr<Former> DecodeFormer(std::string_view bytes) {
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a former form is wrong");
  }
  Decoder decoder = {.left = bytes};
  bool known = decoder.Bytes(kFormerMagic.size()) == kFormerMagic;
  Former former;
  former.object = TakeId(decoder);
  former.has_bytes = TakeFlag(decoder);
  std::string_view recipe = decoder.Text();
  if (!known || !decoder.ok || !decoder.left.empty()) {
    return absl::DataLossError("A former form is of a form that is not known");
  }
  if (!recipe.empty()) {
    ASSIGN_OR_RETURN(former.recipe, DecodeRecipe(recipe));
  }
  return former;
}

}  // namespace refold
