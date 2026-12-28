// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/note.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "refold/core/encoding.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"

namespace refold {
namespace {

// The numbers are the versions of these forms.
constexpr std::string_view kRootMagic = "refold root 1\n";
// Of a root of the deep archive. A refold that knows no modes refuses it.
constexpr std::string_view kDeepRootMagic = "refold deep root 1\n";
constexpr std::string_view kFormerMagic = "refold former 1\n";
constexpr std::string_view kTriedMagic = "refold tried 1\n";

// 0 or 1: anything else is not what was written.
bool TakeFlag(Decoder &decoder) {
  uint64_t number = decoder.Number();
  if (number > 1) decoder.ok = false;
  return number == 1;
}

}  // namespace

std::string EncodeRoot(const Root &root) {
  std::string out(root.mode == Mode::kDeep ? kDeepRootMagic : kRootMagic);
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

std::string EncodeTried(const Tried &tried) {
  std::string out(kTriedMagic);
  AppendId(out, tried.object);
  AppendNumber(out, tried.candidates.size());
  for (const auto &[name, number] : tried.candidates) {
    AppendText(out, name);
    AppendNumber(out, number);
  }
  AppendHash(out);
  return out;
}

absl::StatusOr<Root> DecodeRoot(std::string_view bytes) {
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a root is wrong");
  }
  Decoder decoder = {.left = bytes};
  Root root;
  if (decoder.left.starts_with(kDeepRootMagic)) root.mode = Mode::kDeep;
  std::string_view magic =
      root.mode == Mode::kDeep ? kDeepRootMagic : kRootMagic;
  bool known = decoder.Bytes(magic.size()) == magic;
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

absl::StatusOr<Tried> DecodeTried(std::string_view bytes) {
  std::string_view whole = bytes;
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a note of what was tried is wrong");
  }
  Decoder decoder = {.left = bytes};
  bool known = decoder.Bytes(kTriedMagic.size()) == kTriedMagic;
  Tried tried;
  tried.object = TakeId(decoder);
  uint64_t count = decoder.Number();
  for (uint64_t i = 0; decoder.ok && i < count; ++i) {
    std::string name(decoder.Text());
    tried.candidates[std::move(name)] = static_cast<uint32_t>(decoder.Number());
  }
  // Nor is it one if the names are in another order, or a number is too large.
  if (!known || !decoder.ok || EncodeTried(tried) != whole) {
    return absl::DataLossError(
        "A note of what was tried is of a form that is not known");
  }
  return tried;
}

}  // namespace refold
