// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the store writes down about an object beside it (DESIGN.md, "Better
// compression in later versions").
#ifndef REFOLD_CORE_NOTE_H_
#define REFOLD_CORE_NOTE_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "refold/core/mode.h"
#include "refold/core/recipe.h"

namespace refold {

// That the store was asked to keep an object. It keeps what that is made from
// for its sake, and nothing else.
struct Root {
  ObjectId object;
  // Whether it is one, whose files are then kept too.
  bool is_manifest = false;
  // Of the object, and of what it is made from unless a normal root needs that
  // too.
  Mode mode = Mode::kNormal;

  bool operator==(const Root &) const = default;
};

// What the store had of an object before its recipe, until that is proved once
// more and the former form is freed.
struct Former {
  ObjectId object;
  // Whether it had the object's own bytes, which nobody asked for since.
  bool has_bytes = false;
  std::optional<Recipe> recipe;

  bool operator==(const Former &) const = default;
};

// With which candidates a better form of an object was looked for, whether or
// not one was found.
struct Tried {
  ObjectId object;
  // By name: the greatest number (refold/upgrade.h).
  std::map<std::string, uint32_t> candidates;

  bool operator==(const Tried &) const = default;
};

// Two equal ones have the same bytes.
std::string EncodeRoot(const Root &root);
std::string EncodeFormer(const Former &former);
std::string EncodeTried(const Tried &tried);

// kDataLoss unless `bytes` are what the function above wrote.
absl::StatusOr<Root> DecodeRoot(std::string_view bytes);
absl::StatusOr<Former> DecodeFormer(std::string_view bytes);
absl::StatusOr<Tried> DecodeTried(std::string_view bytes);

}  // namespace refold

#endif  // REFOLD_CORE_NOTE_H_
