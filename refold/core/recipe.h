// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How an object is made of others, as the store keeps it (DESIGN.md, "Objects
// and recipes"). A recipe that is lost or damaged is an object lost, so its
// bytes end in a hash of the rest.
#ifndef REFOLD_CORE_RECIPE_H_
#define REFOLD_CORE_RECIPE_H_

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/encoding.h"

namespace refold {

// The BLAKE3 of an object's bytes, which is its name.
struct ObjectId {
  std::array<uint8_t, 32> hash{};

  std::string Hex() const;
  // nullopt for anything but what Hex writes.
  static std::optional<ObjectId> FromHex(std::string_view hex);

  auto operator<=>(const ObjectId &) const = default;
  template <typename H>
  friend H AbslHashValue(H state, const ObjectId &id) {
    return H::combine(std::move(state), id.hash);
  }
};

struct Recipe {
  ObjectId object;
  uint64_t size = 0;
  // The Function (refold/core/pieces.h) and what it is given.
  std::string function;
  uint32_t version = 0;
  std::string parameters;
  std::vector<ObjectId> inputs;
  // Of each input, so that it need not be opened before it is read. 0 if that
  // is not known. The store sets them.
  std::vector<uint64_t> input_sizes{};
  // The version of refold that made the object by it and compared the two. The
  // store sets it.
  std::string proved_by{};

  bool operator==(const Recipe &) const = default;
};

// Appends the id, and takes it. As in refold/core/encoding.h.
void AppendId(std::string &out, const ObjectId &id);
ObjectId TakeId(Decoder &decoder);

// Appends the hash of all that `out` has, and takes such a hash from the end:
// false if it is wrong.
void AppendHash(std::string &out);
bool TakeHash(std::string_view &bytes);

// To open an object, its whole recipe is read, so a longer one is refused.
constexpr size_t kMostRecipeBytes = size_t{1} << 23;
// Of `proved_by`. Who plans a recipe does not know it yet.
constexpr size_t kMostVersionBytes = 256;

// Two equal recipes have the same bytes.
std::string EncodeRecipe(const Recipe &recipe);

// kDataLoss unless `bytes` are what EncodeRecipe wrote, at most
// kMostRecipeBytes of them.
absl::StatusOr<Recipe> DecodeRecipe(std::string_view bytes);

}  // namespace refold

#endif  // REFOLD_CORE_RECIPE_H_
