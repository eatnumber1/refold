// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether the values that a sound does not have say something, so that a
// record had better number those that it has (refold/sound_values.h). What is
// stored can be read whatever this says.
#ifndef REFOLD_MISSING_VALUES_H_
#define REFOLD_MISSING_VALUES_H_

#include <cstdint>
#include <span>

#include "refold/sound_values.h"

namespace refold {

// Of how often each value comes, in the order of SoundValues::PlaceOf(): about
// how many bits a record is smaller if it need not say which of the missing
// values a sample does not have. 0 if no more are missing than by chance: any
// short sound lacks some of the values that it could have. Many are after a
// sound was made louder.
double BitsOfMissingValues(std::span<const uint64_t> counts);

}  // namespace refold

#endif  // REFOLD_MISSING_VALUES_H_
