// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The samples of 10 bits that Lytro's cameras write (refold/ten_bits.h).
//
// Claim: any 5 bytes are made again from the 4 samples in them, and none of
// these is larger than 10 bits can say.
#include <cstdint>

#include "refold/core/proof/harness.h"

#ifndef PROVED_HEADER
#define PROVED_HEADER "refold/ten_bits.h"
#endif
#include PROVED_HEADER

int main() {
  refold::TenBitBytes bytes = {refold::AnyByte(), refold::AnyByte(),
                               refold::AnyByte(), refold::AnyByte(),
                               refold::AnyByte()};
  refold::TenBitSamples samples = refold::TenBitSamplesOf(bytes);
  refold::Check(samples[0] <= refold::kMostTenBitSample &&
                    samples[1] <= refold::kMostTenBitSample &&
                    samples[2] <= refold::kMostTenBitSample &&
                    samples[3] <= refold::kMostTenBitSample,
                "in-range");
  refold::TenBitBytes again = refold::TenBitBytesOf(samples);
  refold::Check(again[0] == bytes[0] && again[1] == bytes[1] &&
                    again[2] == bytes[2] && again[3] == bytes[3],
                "high");
  refold::Check(again[4] == bytes[4], "low");
  refold::Reached();
  return 0;
}
