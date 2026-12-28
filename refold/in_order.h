// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Packs the parts of something side by side, and writes them in their order.
#ifndef REFOLD_IN_ORDER_H_
#define REFOLD_IN_ORDER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "refold/computing.h"
#include "ringwork/co.h"
#include "ringwork/sequence.h"
#include "ringwork/status_macros.h"

namespace refold {

// What the coroutines of PackInOrder share.
template <typename Packer>
struct Packing {
  Packer &packer;
  co::Sequence reads = {};
  co::Sequence writes = {};
  // The first failure. Those after it only say that they were cancelled.
  absl::Status failure = absl::OkStatus();
  bool at_end = false;
};

// Runs `call`, which may block, on another thread.
template <typename Call>
co::Co<std::invoke_result_t<Call &>> Elsewhere(Call &call) {
  std::optional<std::invoke_result_t<Call &>> result;
  CO_RETURN_IF_ERROR((co_await co::Blocking([&] {
                       result.emplace(call());
                       return 0;
                     })).status());
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the call was made.
  co_return *std::move(result);
}

// Packs part `number`. False when there are not so many.
template <typename Packer>
co::Co<absl::StatusOr<bool>> PackOne(Packing<Packer> &packing,
                                     uint64_t number) {
  CO_RETURN_IF_ERROR(co_await packing.reads.Wait(number));
  std::optional<typename Packer::Part> part;
  if (!packing.at_end) {
    auto read = [&] { return packing.packer.Read(); };
    CO_ASSIGN_OR_RETURN(part, co_await Elsewhere(read));
    packing.at_end = !part.has_value();
  }
  packing.reads.Pass();
  if (!part.has_value()) co_return false;
  CO_RETURN_IF_ERROR(co_await packing.packer.Pack(*part));
  CO_RETURN_IF_ERROR(co_await packing.writes.Wait(number));
  auto write = [&] { return packing.packer.Write(*part); };
  CO_RETURN_IF_ERROR(co_await Elsewhere(write));
  packing.writes.Pass();
  co_return true;
}

// Packs part `first` and each `among`th after it. All of these take a turn at
// the end too, or one that waits for a later turn would wait for ever.
template <typename Packer>
co::Co<absl::Status> PackSome(Packing<Packer> &packing, uint64_t first,
                              uint64_t among) {
  for (uint64_t number = first;; number += among) {
    absl::StatusOr<bool> is_packed = co_await PackOne(packing, number);
    packing.failure.Update(is_packed.status());
    if (!is_packed.ok()) co_return is_packed.status();
    if (!*is_packed) co_return absl::OkStatus();
  }
}

// Runs PackSome for each first number from `first` to before `among`.
template <typename Packer>
// WhenAll takes a fixed number of coroutines.
// NOLINTNEXTLINE(misc-no-recursion): the depth is how many run side by side.
co::Co<absl::Status> PackAll(Packing<Packer> &packing, uint64_t first,
                             uint64_t among) {
  if (first + 1 == among) co_return co_await PackSome(packing, first, among);
  co_await co::WhenAll(PackSome(packing, first, among),
                       PackAll(packing, first + 1, among));
  co_return packing.failure;
}

// Reads, packs and writes until there is no more. At most `at_a_time` parts
// exist at once. `packer` has a type Part and these. Read and Write may block,
// and neither runs twice at once, but one may run while the other does:
//
//   // Gives the next part, or nothing after the last.
//   absl::StatusOr<std::optional<Part>> Read();
//   // What takes long, by Computing::Pack, for several parts at once.
//   co::Co<absl::Status> Pack(Part &part);
//   // Takes the parts in the order in which Read gave them.
//   absl::Status Write(Part &part);
template <typename Packer>
absl::Status PackInOrder(Computing &computing, size_t at_a_time,
                         Packer &packer) {
  Packing<Packer> packing = {.packer = packer};
  return computing.Run(PackAll(packing, 0, at_a_time));
}

}  // namespace refold

#endif  // REFOLD_IN_ORDER_H_
