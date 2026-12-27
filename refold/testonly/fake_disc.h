// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_TESTONLY_FAKE_DISC_H_
#define REFOLD_TESTONLY_FAKE_DISC_H_

#include <cstdint>
#include <vector>

#include "refold/chd_track.h"

namespace refold {

// An image of a CD that nobody made, with the same bytes each time.
struct FakeDisc {
  std::vector<ChdTrack> tracks;
  std::vector<uint8_t> image;
};

// Tracks of every raw kind. Their lengths are not multiples of 4, so that
// there are frames between them that are not in the image.
FakeDisc MixedDisc();

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_DISC_H_
