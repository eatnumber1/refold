// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Headers of H.265 that no encoder here writes, by hand (ITU-T H.265, 7.3.2 and
// 7.3.6).
#ifndef REFOLD_TESTONLY_H265_PAYLOADS_H_
#define REFOLD_TESTONLY_H265_PAYLOADS_H_

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "refold/h265_headers.h"
#include "refold/testonly/h264_payloads.h"

namespace refold {

// What a set may also say, and a slice does not depend on.
struct H265Extras {
  // sps_max_sub_layers_minus1
  uint32_t layers = 0;
  // A window, lists of scaling weights, and what a player should know (VUI and
  // HRD).
  bool has_all = false;
};

// Sets that say what the struct does, that of the sequence with number `id`.
// A struct with sizes that no stream may have gives a set that says so.
std::vector<uint8_t> H265VideoPayload();
std::vector<uint8_t> H265SequencePayload(const H265Sequence &sequence,
                                         uint32_t id = 0,
                                         const H265Extras &extras = {});
std::vector<uint8_t> H265ParametersPayload(const H265Parameters &parameters,
                                           uint32_t id = 0,
                                           const H265Extras &extras = {});

// What a slice's header says beyond H265ParameterSets::Slice.
struct H265SlicePlace {
  uint32_t unit_type = 1;
  uint32_t order = 0;
  // Which set of the sequence says what it refers to, or a set of its own; or
  // one that says how it differs from the last set of the sequence, by one
  // picture more.
  uint32_t reference_set = 0;
  std::optional<H265ReferenceSet> own_set = std::nullopt;
  bool goes_on_from_last = false;
  // The orders of pictures that it refers to for a long time.
  std::vector<uint32_t> long_term = {};
  // And those of them that the sequence says, by their numbers there.
  std::vector<uint32_t> known_long_term = {};
  // Whether a slice of B has vectors from a picture of its second list.
  bool has_motion_of_second = false;
  // How many pictures it refers to.
  uint32_t used = 0;
};
// The header up to its data. The sizes of its parts are 0.
std::vector<uint8_t> H265SliceBeginningOf(const H265ParameterSets::Slice &slice,
                                          const H265SlicePlace &place);

// A unit of the first temporal layer, without a start code.
std::vector<uint8_t> H265Unit(uint32_t type, std::span<const uint8_t> payload);

}  // namespace refold

#endif  // REFOLD_TESTONLY_H265_PAYLOADS_H_
