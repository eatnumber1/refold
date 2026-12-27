// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef REFOLD_TESTONLY_FAKE_SUBCHANNEL_H_
#define REFOLD_TESTONLY_FAKE_SUBCHANNEL_H_

#include <cstdint>
#include <random>
#include <string>

#include "refold/cd_sheet.h"

namespace refold {

// The subchannel data of the `sectors` of the sheet's one file, as a CloneCD
// .sub file has it: 12 bytes of each of the channels P to W. P marks the gaps.
// Q has the place on the disc (ECMA-130, section 22), and in one of 100 sectors
// a catalogue number or an ISRC that nobody has. The others are empty. A byte
// of one of 50 sectors was read wrong.
std::string FakeSubchannel(const CdSheet &sheet, uint64_t sectors,
                           std::mt19937 &random);

}  // namespace refold

#endif  // REFOLD_TESTONLY_FAKE_SUBCHANNEL_H_
