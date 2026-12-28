// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object that a function makes, with all that it needs.
#ifndef REFOLD_TESTONLY_OWN_H_
#define REFOLD_TESTONLY_OWN_H_

#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"
#include "refold/function_set.h"

namespace refold {

// A list of them, which braces cannot make.
template <class... B>
std::vector<std::unique_ptr<const Bytes>> Own(std::unique_ptr<B>... bytes) {
  std::vector<std::unique_ptr<const Bytes>> all;
  (all.push_back(std::move(bytes)), ...);
  return all;
}

// `bytes`, which must outlive it, for who takes an owned one.
std::unique_ptr<const Bytes> View(const Bytes &bytes);
// To give them to a function.
std::vector<const Bytes *> Borrow(
    std::span<const std::unique_ptr<const Bytes>> bytes);

// What `function` makes, which must outlive it. It owns the inputs.
absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    const Function &function, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs);
// It owns the function too.
absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    std::unique_ptr<const Function> function, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs);
// What the first of `functions` makes. It owns them all.
absl::StatusOr<std::unique_ptr<const Bytes>> OpenOwning(
    Functions functions, std::string_view parameters,
    std::vector<std::unique_ptr<const Bytes>> inputs);

}  // namespace refold

#endif  // REFOLD_TESTONLY_OWN_H_
