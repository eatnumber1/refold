// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of the core share: any value, a condition assumed and one
// checked. Each proof is by induction, of a loop of any length, and names its
// invariant in one function, Invariant.
#ifndef REFOLD_CORE_PROOF_HARNESS_H_
#define REFOLD_CORE_PROOF_HARNESS_H_

#include <cstdint>
#include <string_view>

#include "bedrock/proof/crucible.h"

namespace refold {

inline void Assume(bool condition) {
  bedrock::CrucibleAssume(static_cast<uint8_t>(condition), __FILE__, __LINE__);
}

// crux names `what`, a literal, when it disproves the condition.
inline void Check(bool condition, std::string_view what) {
  bedrock::CrucibleAssert(static_cast<uint8_t>(condition), what.data(), 0);
}

// Last in each harness: a run built to fail here shows that the proof is of
// some input at all.
inline void Reached() {
#ifdef VACUITY
  Check(false, "vacuity");
#endif
}

inline uint64_t AnyNumber() {
  return static_cast<uint64_t>(bedrock::CrucibleInt64("number"));
}
inline bool AnyBool() { return (bedrock::CrucibleInt8("bool") & 1) != 0; }
inline uint8_t AnyByte() {
  return static_cast<uint8_t>(bedrock::CrucibleInt8("byte"));
}

// Whether `k` is one of the `count` numbers from `begin`, which do not pass the
// largest. (In one comparison: clang makes of two a subtraction that crux calls
// undefined where `k` is less, though nothing uses it then.)
inline bool IsIn(uint64_t k, uint64_t begin, uint64_t count) {
  return k - begin < count;
}

}  // namespace refold

#endif  // REFOLD_CORE_PROOF_HARNESS_H_
