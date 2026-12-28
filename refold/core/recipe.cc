// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/recipe.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "bedrock/span_of.h"
#include "refold/core/encoding.h"
#include "refold/hash.h"

namespace refold {
namespace {

// The number is the version of this form.
constexpr std::string_view kMagic = "refold recipe 2\n";

std::string TextOf(std::span<const uint8_t> bytes) {
  return {bytes.begin(), bytes.end()};
}

std::string HashOf(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return TextOf(hash.Digest());
}

}  // namespace

std::string ObjectId::Hex() const {
  return absl::BytesToHexString(TextOf(hash));
}

std::optional<ObjectId> ObjectId::FromHex(std::string_view hex) {
  std::string bytes;
  ObjectId id;
  if (hex.size() != 2 * id.hash.size() ||
      absl::c_any_of(hex,
                     [](char c) {
                       return absl::ascii_isupper(
                           static_cast<unsigned char>(c));
                     }) ||
      !absl::HexStringToBytes(hex, &bytes)) {
    return std::nullopt;
  }
  Decoder decoder = {.left = bytes};
  return TakeId(decoder);
}

void AppendId(std::string &out, const ObjectId &id) { out += TextOf(id.hash); }

ObjectId TakeId(Decoder &decoder) {
  ObjectId id;
  std::string_view bytes = decoder.Bytes(id.hash.size());
  absl::c_transform(bytes, id.hash.begin(),
                    [](char c) { return static_cast<uint8_t>(c); });
  return id;
}

void AppendHash(std::string &out) { out += HashOf(out); }

bool TakeHash(std::string_view &bytes) {
  size_t hash_size = ObjectId().hash.size();
  if (bytes.size() < hash_size) return false;
  std::string_view hash = bytes.substr(bytes.size() - hash_size);
  bytes.remove_suffix(hash_size);
  return HashOf(bytes) == hash;
}

std::string EncodeRecipe(const Recipe &recipe) {
  std::string out(kMagic);
  AppendId(out, recipe.object);
  AppendNumber(out, recipe.size);
  AppendText(out, recipe.function);
  AppendNumber(out, recipe.version);
  AppendText(out, recipe.parameters);
  AppendText(out, recipe.proved_by);
  AppendNumber(out, recipe.inputs.size());
  for (const ObjectId &input : recipe.inputs) AppendId(out, input);
  AppendHash(out);
  return out;
}

absl::StatusOr<Recipe> DecodeRecipe(std::string_view bytes) {
  Recipe recipe;
  size_t hash_size = recipe.object.hash.size();
  if (bytes.size() > kMostRecipeBytes) {
    return absl::DataLossError("A recipe is too long");
  }
  if (!TakeHash(bytes)) {
    return absl::DataLossError("The hash of a recipe is wrong");
  }

  Decoder decoder = {.left = bytes};
  bool known = decoder.Bytes(kMagic.size()) == kMagic;
  recipe.object = TakeId(decoder);
  recipe.size = decoder.Number();
  recipe.function = decoder.Text();
  recipe.version = decoder.Number32();
  recipe.parameters = decoder.Text();
  recipe.proved_by = decoder.Text();
  uint64_t inputs = decoder.Number();
  if (!known || !decoder.ok || decoder.left.size() % hash_size != 0 ||
      decoder.left.size() / hash_size != inputs) {
    return absl::DataLossError("A recipe is of a form that is not known");
  }
  while (!decoder.left.empty()) recipe.inputs.push_back(TakeId(decoder));
  return recipe;
}

}  // namespace refold
