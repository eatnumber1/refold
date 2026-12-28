// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Headers of H.265 slices of all kinds that refold knows.
#ifndef REFOLD_TESTONLY_H265_RANDOM_SLICES_H_
#define REFOLD_TESTONLY_H265_RANDOM_SLICES_H_

#include <cstdint>
#include <random>

#include "refold/h265_headers.h"
#include "refold/testonly/h265_payloads.h"

namespace refold {

// A slice of a whole picture, which is small, with sets of its own. Its header
// has what a stream may say, but not where its data begins.
H265ParameterSets::Slice H265AnySlice(std::mt19937 &random);
// What its header may say beyond that.
H265SlicePlace H265AnyPlace(const H265ParameterSets::Slice &slice,
                            std::mt19937 &random);

}  // namespace refold

#endif  // REFOLD_TESTONLY_H265_RANDOM_SLICES_H_
