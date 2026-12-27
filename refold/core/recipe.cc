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
#include "refold/hash.h"

namespace refold {
namespace {

// The number is the version of this form.
constexpr std::string_view kMagic = "refold recipe 1\n";
constexpr int kByteBits = 8;

std::string TextOf(std::span<const uint8_t> bytes) {
  return {bytes.begin(), bytes.end()};
}

// Numbers are 8 bytes, the lowest first.
void AppendNumber(std::string &out, uint64_t number) {
  for (size_t i = 0; i < sizeof(number); ++i) {
    out.push_back(static_cast<char>(number & 0xFF));
    number >>= kByteBits;
  }
}

std::string HashOf(std::string_view bytes) {
  Blake3 hash;
  hash.Update(bedrock::BlobOf(bytes));
  return TextOf(hash.Digest());
}

// Takes the parts of a recipe from the front of its bytes. After a part that
// is not all there, `ok` is false and the rest is empty.
struct Reader {
  std::string_view left;
  bool ok = true;

  std::string_view Bytes(uint64_t count) {
    if (count > left.size()) {
      ok = false;
      left = {};
      return {};
    }
    std::string_view bytes = left.substr(0, static_cast<size_t>(count));
    left.remove_prefix(bytes.size());
    return bytes;
  }
  uint64_t Number() {
    uint64_t number = 0;
    std::string_view bytes = Bytes(sizeof(number));
    for (size_t i = bytes.size(); i != 0; --i) {
      number = (number << kByteBits) | static_cast<uint8_t>(bytes[i - 1]);
    }
    return number;
  }
  ObjectId Id() {
    ObjectId id;
    std::string_view bytes = Bytes(id.hash.size());
    absl::c_transform(bytes, id.hash.begin(),
                      [](char c) { return static_cast<uint8_t>(c); });
    return id;
  }
};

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
  return Reader{.left = bytes}.Id();
}

std::string EncodeRecipe(const Recipe &recipe) {
  std::string out(kMagic);
  out += TextOf(recipe.object.hash);
  AppendNumber(out, recipe.size);
  AppendNumber(out, recipe.function.size());
  out += recipe.function;
  AppendNumber(out, recipe.version);
  AppendNumber(out, recipe.parameters.size());
  out += recipe.parameters;
  AppendNumber(out, recipe.inputs.size());
  for (const ObjectId &input : recipe.inputs) out += TextOf(input.hash);
  out += HashOf(out);
  return out;
}

absl::StatusOr<Recipe> DecodeRecipe(std::string_view bytes) {
  Recipe recipe;
  size_t hash_size = recipe.object.hash.size();
  if (bytes.size() < hash_size ||
      HashOf(bytes.substr(0, bytes.size() - hash_size)) !=
          bytes.substr(bytes.size() - hash_size)) {
    return absl::DataLossError("The hash of a recipe is wrong");
  }
  bytes.remove_suffix(hash_size);

  Reader reader = {.left = bytes};
  bool known = reader.Bytes(kMagic.size()) == kMagic;
  recipe.object = reader.Id();
  recipe.size = reader.Number();
  recipe.function = reader.Bytes(reader.Number());
  uint64_t version = reader.Number();
  recipe.version = static_cast<uint32_t>(version);
  recipe.parameters = reader.Bytes(reader.Number());
  uint64_t inputs = reader.Number();
  if (!known || !reader.ok || version != recipe.version ||
      reader.left.size() % hash_size != 0 ||
      reader.left.size() / hash_size != inputs) {
    return absl::DataLossError("A recipe is of a form that is not known");
  }
  while (!reader.left.empty()) recipe.inputs.push_back(reader.Id());
  return recipe;
}

}  // namespace refold
