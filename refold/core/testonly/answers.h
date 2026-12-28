// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What tests say about an answer that may be an error.
#ifndef REFOLD_CORE_TESTONLY_ANSWERS_H_
#define REFOLD_CORE_TESTONLY_ANSWERS_H_

#include <optional>
#include <source_location>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace refold {

// A status of code that was given damaged bytes: it did not notice, or it says
// that they are damaged or nothing that it knows. Any other error would be
// taken for one that can pass, or for a fault of the program.
MATCHER(IsOkOrDamage, "is OK, DATA_LOSS or UNIMPLEMENTED") {
  const absl::Status &status = arg;
  return status.ok() || absl::IsDataLoss(status) ||
         absl::IsUnimplemented(status);
}

// The value, or a failure of the test and a value to go on with. For helpers
// that return a value, where ASSERT_OK_AND_ASSIGN cannot stand.
template <typename T>
T ValueOrFailure(absl::StatusOr<T> value,
                 std::source_location place = std::source_location::current()) {
  if (value.ok()) return *std::move(value);
  ADD_FAILURE_AT(place.file_name(), static_cast<int>(place.line()))
      << value.status();
  return T();
}

// The value, or an error if there is none. For ASSERT_OK_AND_ASSIGN, so that
// nothing after it has an optional to look into.
template <typename T>
absl::StatusOr<T> Present(std::optional<T> value) {
  if (!value.has_value()) {
    return bedrock::NotFoundErrorBuilder() << "There is no value";
  }
  return *std::move(value);
}
template <typename T>
absl::StatusOr<T> Present(absl::StatusOr<std::optional<T>> value) {
  if (!value.ok()) return value.status();
  return Present(*std::move(value));
}

}  // namespace refold

#endif  // REFOLD_CORE_TESTONLY_ANSWERS_H_
